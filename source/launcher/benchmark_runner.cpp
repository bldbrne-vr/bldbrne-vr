// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
// LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
// changes under the same licence, and release any model trained on this file as it requires.
#include "benchmark.h"
#include "benchmark_gpu.h"
#include "benchmark_process.h"
#define VK_NO_PROTOTYPES
#include "benchmark_fsr4.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <limits>
#include <mutex>
#include <optional>
#include <sstream>
#include <thread>

namespace Launcher::Benchmark {
namespace {
using ScanProcess::Child;
using ScanProcess::Handle;

// Once per scan, before timing any candidates. Use the same Vulkan version as
// the game, without creating a logical device or changing the OpenXR session.
std::optional<bool> ProbeScanFsr4(const SystemInfo& gpu) {
    if (gpu.gpu_uuid.empty()) return std::nullopt;
    // Keep the system loader resident as in ProbeMultiview (overlay threads).
    static const HMODULE lib = LoadLibraryExW(L"vulkan-1.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!lib) return std::nullopt;
    const auto proc = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
        reinterpret_cast<void*>(GetProcAddress(lib, "vkGetInstanceProcAddr")));
    if (!proc) return std::nullopt;
    const auto create = reinterpret_cast<PFN_vkCreateInstance>(proc(nullptr, "vkCreateInstance"));
    const auto destroy = reinterpret_cast<PFN_vkDestroyInstance>(
        reinterpret_cast<void*>(GetProcAddress(lib, "vkDestroyInstance")));
    if (!create || !destroy) return std::nullopt;
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "Bldbrne-VR launcher";
    app.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    info.pApplicationInfo = &app;
    VkInstance instance{};
    if (create(&info, nullptr, &instance) != VK_SUCCESS || !instance) return std::nullopt;
    struct Close {
        VkInstance instance;
        PFN_vkDestroyInstance destroy;
        ~Close() { destroy(instance, nullptr); }
    } close{instance, destroy};
    return ScanFsr4Support(proc, instance, gpu.gpu_uuid, gpu.driver);
}

bool ReadyToRun(const std::atomic_bool& cancel) {
    return ScanProcess::Ready(cancel, RunningRuntimePid,
        [](auto delay) { std::this_thread::sleep_for(delay); });
}

void Environment(LaunchPlan &p, const std::map<std::wstring, std::wstring> &extra) {
    std::map<std::wstring, std::wstring> entries;
    for (const wchar_t *at = p.environment.data(); at && *at; at += wcslen(at) + 1) {
        std::wstring e(at);
        auto n = e.find(L'=', e.starts_with(L"=") ? 1 : 0);
        if (n != std::wstring::npos)
            entries[e.substr(0, n)] = e.substr(n + 1);
    }
    for (auto &[k, v] : extra) {
        for (auto it = entries.begin(); it != entries.end();) {
            if (_wcsicmp(it->first.c_str(), k.c_str()) == 0)
                it = entries.erase(it);
            else
                ++it;
        }
        entries[k] = v;
    }
    p.environment.clear();
    for (auto &[k, v] : entries) {
        auto e = k + L"=" + v;
        p.environment.insert(p.environment.end(), e.begin(), e.end());
        p.environment.push_back(0);
    }
    p.environment.push_back(0);
}
fs::path SafeRelative(const std::string &text) {
    auto p = fs::path(Wide(text));
    if (p.empty() || p.is_absolute() || p.has_root_name() || text.find(':') != std::string::npos)
        throw std::runtime_error("Invalid benchmark package path.");
    for (auto &part : p)
        if (part == L".." || part == L".")
            throw std::runtime_error("Invalid benchmark package path.");
    return p;
}
void NoLinks(const fs::path &root, const fs::path &relative) {
    auto current = root;
    const auto root_attributes = GetFileAttributesW(root.c_str());
    if (root_attributes != INVALID_FILE_ATTRIBUTES &&
        (root_attributes & FILE_ATTRIBUTE_REPARSE_POINT))
        throw std::runtime_error("Benchmark package root is redirected.");
    for (auto &part : relative) {
        current /= part;
        const auto attributes = GetFileAttributesW(current.c_str());
        if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
            throw std::runtime_error(
                "Benchmark package or destination contains a redirected path.");
    }
}
double Seconds(FILETIME f) {
    ULARGE_INTEGER v{};
    v.LowPart = f.dwLowDateTime;
    v.HighPart = f.dwHighDateTime;
    return v.QuadPart / 1e7;
}
struct Cpu {
    double process{}, system{};
    size_t log_bytes{};
    std::chrono::steady_clock::time_point time;
    bool valid{};
};
Cpu ReadCpu(HANDLE process, size_t bytes) {
    FILETIME create{}, exit{}, kernel{}, user{}, idle{}, syskernel{}, sysuser{};
    Cpu s;
    s.time = std::chrono::steady_clock::now();
    s.log_bytes = bytes;
    s.valid = GetProcessTimes(process, &create, &exit, &kernel, &user) &&
              GetSystemTimes(&idle, &syskernel, &sysuser);
    s.process = Seconds(kernel) + Seconds(user);
    s.system = Seconds(syskernel) + Seconds(sysuser) - Seconds(idle);
    return s;
}
void CopyCache(const fs::path &from, const fs::path &to) {
    if (!fs::is_directory(from))
        return;
    for (auto &e : fs::recursive_directory_iterator(from)) {
        auto rel = e.path().lexically_relative(from);
        NoLinks(from, rel);
        if (e.is_regular_file()) {
            fs::create_directories((to / rel).parent_path());
            fs::copy_file(e.path(), to / rel, fs::copy_options::overwrite_existing);
        }
    }
}
} // namespace
std::string FileHash(const fs::path &p) { return FileSha256(p); }
bool UsePresentationStartup(const Json &manifest, const fs::path &runtime) {
    const auto startup=manifest.value("startup_navigation",std::string("timed"));
        if(startup!="timed" && startup!="presentation-v1")
            throw std::runtime_error("Unsupported benchmark startup protocol. Update the benchmark package.");
        const bool presentation_startup=startup=="presentation-v1";
        if(presentation_startup) {
            // Inspect exports only: do not run DllMain or load dependencies into the launcher.
            const auto module=LoadLibraryExW(runtime.c_str(),nullptr,DONT_RESOLVE_DLL_REFERENCES);
            if(!module) throw std::runtime_error("Cannot inspect benchmark startup capability.");
            const bool supported=GetProcAddress(module,"BbvrBenchmarkStartupV1")!=nullptr;
            FreeLibrary(module);
            if(!supported) throw std::runtime_error("Benchmark package requests startup recovery but its runtime does not support it.");
        }
    return presentation_startup;
}
static fs::path CreateHeadsetFolder() {
    const auto name = L"bbvr-headset-" + std::to_wstring(GetCurrentProcessId()) +
                      L"-" + std::to_wstring(GetTickCount64());
    std::error_code ec;
    const auto create = [&](const fs::path& base) -> fs::path {
        // Only hand cleanup a directory we created. Never reuse an earlier probe's report.
        for (unsigned attempt = 0; attempt < 8; ++attempt) {
            const auto folder = base / (attempt ? name + L"-" + std::to_wstring(attempt) : name);
            if (fs::create_directory(folder, ec)) return folder;
            if (ec && ec != std::errc::file_exists) break;
        }
        return {};
    };

    const auto temp = fs::temp_directory_path(ec);
    if (!ec && temp.is_absolute()) {
        auto folder = create(temp);
        if (!folder.empty()) return folder;
    }

    // Some Windows installations deny access to TEMP. Keep the same isolated working
    // directory and relative report path under the launcher's data root instead.
    const auto root = Paths::Default().root;
    fs::create_directories(root, ec);
    if (!ec) {
        auto folder = create(root);
        if (!folder.empty()) return folder;
    }
    throw std::runtime_error("Cannot create a temporary folder for headset detection. "
                             "Check write access to TEMP or " + PathText(root) + ".");
}

Headset ScanHeadset(const fs::path &runtime, const std::atomic_bool* cancel) {
    if (cancel && cancel->load()) throw std::runtime_error("Headset detection cancelled.");
    const auto folder = CreateHeadsetFolder();
    const auto output = folder / L"headset.json";
    struct ScanFiles {
        fs::path output, folder;
        ~ScanFiles() {
            std::error_code ec;
            fs::remove(output, ec);
            fs::remove(folder, ec);
        }
    } cleanup{output, folder};
    LaunchPlan plan{runtime, folder};
    plan.command =
        Quote(ArgumentPath(runtime)) + L" --benchmark-headset headset.json";
    Child child(plan, false);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    for (;;) {
        // Unwinding stops only the probe root, never services started by OpenXR.
        if (cancel && cancel->load()) throw std::runtime_error("Headset detection cancelled.");
        const auto wait = WaitForSingleObject(child.Process(), 100);
        if (wait == WAIT_OBJECT_0) break;
        if (wait != WAIT_TIMEOUT) throw std::runtime_error("Cannot wait for headset detection.");
        if (std::chrono::steady_clock::now() >= deadline)
            throw std::runtime_error("Headset scan timed out. Check the active OpenXR runtime.");
    }
    DWORD exit{};
    if (!GetExitCodeProcess(child.Process(), &exit))
        throw std::runtime_error("Could not read the headset check result.");
    if (exit == 2) {
        if (fs::exists(output)) {
            const auto report = Json::parse(Read(output), nullptr, false);
            if (report.contains("error") && report["error"].is_string()) {
                const auto message = report["error"].get<std::string>();
                if (!message.empty()) throw std::runtime_error(message);
            }
        }
        throw std::runtime_error("OpenXR could not confirm a headset. Enter PC VR and check "
                                 "the active OpenXR runtime.");
    }
    if (exit)
        throw std::runtime_error("The headset check stopped with exit code " + std::to_string(exit) +
                                 ". Check the bundled runtime and try again.");
    if (!fs::exists(output))
        throw std::runtime_error("The headset check produced no report. Check the bundled runtime.");
    auto j = Json::parse(Read(output));
    if (j.value("benchmark_telemetry", 0) != 1)
        throw std::runtime_error("This runtime lacks release benchmark telemetry. "
                                 "Update the bundled runtime first.");
    Headset h{j.at("name"), j.at("width"), j.at("height"), j.at("max_width"), j.at("max_height")};
    for (unsigned i = 0; i < 2; ++i)
        if (h.width[i] < 64 || h.height[i] < 64 || h.width[i] > 8192 || h.height[i] > 8192 ||
            h.width[i] > h.max_width || h.height[i] > h.max_height)
            throw std::runtime_error("Headset reported unsupported dimensions.");
    ReadHeadsetGpu(j, h);
    h.refresh_hz = j.value("refresh_hz", 0.0f);
    return h;
}
void CopyFixture(const fs::path &package, const fs::path &destination,
                 const std::string &save_folder) {
    if (save_folder.size() != 9 ||
        !std::all_of(save_folder.begin(), save_folder.end(),
                     [](char c) { return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); }))
        throw std::runtime_error("Invalid game save folder for the benchmark save.");
    // 1000/savedata/<the fixture's title>/SPRJ0005/... -> 1000/savedata/<save_folder>/...
    const auto in_game_folder = [&](const fs::path &rel) {
        // Only a file under 1000/savedata/<title>/: a shorter path would run past its end.
        if (std::distance(rel.begin(), rel.end()) < 4 || *std::next(rel.begin()) != "savedata")
            throw std::runtime_error("Benchmark save path is not under savedata.");
        auto it = rel.begin();
        fs::path out = *it++;
        out /= *it++;
        ++it;
        out /= save_folder;
        for (; it != rel.end(); ++it)
            out /= *it;
        return out;
    };
    const auto manifest = Json::parse(Read(package / "manifest.json"));
    if (manifest.at("schema") != 1 || !manifest.at("files").is_array() ||
        manifest.at("files").empty())
        throw std::runtime_error("Unsupported or empty benchmark fixture.");
    if (fs::exists(destination))
        throw std::runtime_error("Benchmark save destination must be new.");
    for (auto &f : manifest.at("files")) {
        const auto rel = SafeRelative(f.at("path").get<std::string>());
        const auto generic = rel.generic_string();
        if (!generic.starts_with("1000/savedata/") ||
            generic.find("/SPRJ0005/") == std::string::npos)
            throw std::runtime_error("Fixture manifest contains files outside the benchmark save.");
        NoLinks(package / "home", rel);
        if (FileHash(package / "home" / rel) != f.at("sha256").get<std::string>())
            throw std::runtime_error("Benchmark save failed integrity verification.");
    }
    fs::create_directories(destination);
    for (auto &f : manifest.at("files")) {
        const auto rel = SafeRelative(f.at("path").get<std::string>());
        const auto target = in_game_folder(rel);
        NoLinks(destination, target);
        fs::create_directories((destination / target).parent_path());
        fs::copy_file(package / "home" / rel, destination / target);
    }
}
void PreserveScanCrashes(const fs::path& run) {
    // An early exit may have no result.json. The isolated profile starts clean,
    // so the files themselves are the evidence, including a crash on shutdown.
    const auto logs = fs::path("user") / "log";
    NoLinks(run, logs);
    std::vector<fs::path> names{"crash.txt", "gpu-crash.txt"};
    // The memory dump crash.txt names (builds with logs on; the game keeps at most six).
    if (fs::is_directory(run / logs))
        for (const auto& entry : fs::directory_iterator(run / logs))
            if (entry.path().extension() == ".dmp") names.push_back(entry.path().filename());
    for (const auto& name : names) {
        const auto source = logs / name;
        NoLinks(run, source);
        if (!fs::is_regular_file(run / source)) continue;
        NoLinks(run, name);
        // Never overwrite evidence. A failed copy leaves the original profile
        // intact and the scan unmarked for pruning via the cleanup handler.
        fs::copy_file(run / source, run / name);
    }
}

// Remove only owned paths beneath the scan root, never junction targets or player data.
static void RemoveScanTree(const fs::path& root, const fs::path& relative) {
    const auto base = fs::absolute(root).lexically_normal();
    const auto rel = SafeRelative(PathText(relative));
    const auto target = (base / rel).lexically_normal();
    if (target.lexically_relative(base) != rel) throw std::runtime_error("Invalid scan cleanup path.");
    NoLinks(base, rel);
    if (!fs::exists(target)) return;
    for (const auto& entry : fs::recursive_directory_iterator(target))
        NoLinks(base, entry.path().lexically_relative(base));
    fs::remove_all(target);
}
void PruneScanHistory(const fs::path& root, unsigned keep) {
    if (!fs::is_directory(root)) return;
    NoLinks(root, {});
    std::vector<fs::directory_entry> completed;
    for (const auto& entry : fs::directory_iterator(root)) {
        try {
            NoLinks(root, entry.path().filename());
            if (!entry.is_directory()) continue;
            NoLinks(root, entry.path().filename() / "scan-owner.json");
            const auto text = Read(entry.path() / "scan-owner.json");
            if (text.empty()) continue;
            const auto owner = Json::parse(text);
            if (owner.value("kind", "") == "bbvr-perf-scan" && owner.value("complete", false))
                completed.push_back(entry);
        } catch (...) { /* Unknown/redirected directories are never ours to delete. */ }
    }
    std::sort(completed.begin(), completed.end(), [](const auto& a, const auto& b) {
        return fs::last_write_time(a.path() / "scan-owner.json") > fs::last_write_time(b.path() / "scan-owner.json");
    });
    for (size_t i = keep; i < completed.size(); ++i)
        RemoveScanTree(root, completed[i].path().filename());
}
Report Run(const Request &request, std::atomic_bool &cancel, const Progress &progress) {
    const auto scan_start = std::chrono::steady_clock::now();
    Request q = request;
    std::vector<fs::path> run_folders;
    DWORD unconfirmed_pid = 0;
    const bool adaptive = q.adaptive && q.candidate_ids.empty();
    const bool quick = q.quick && adaptive;
    // Both launcher scans collect the same evidence per run. Thorough spends
    // its larger budget on more configurations, not longer samples.
    if (adaptive)
        q.seconds = 65;
    auto elapsed = [&] {
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - scan_start).count();
    };
    q.target_hz = TargetRate(q.target_hz, q.headset.refresh_hz);
    if (!q.display_hz)
        q.display_hz = q.target_hz;
    const double work_limit=quick ? QuickScanWorkSeconds : LongScanWorkSeconds;
    Report report;
    report.target_hz = q.target_hz;
    report.detected_hz = q.headset.refresh_hz;
    try {
        Handle mutex(CreateMutexW(nullptr, TRUE, L"Local\\BldbrneVRBenchmark"));
        if (!mutex.h || GetLastError() == ERROR_ALREADY_EXISTS)
            throw std::runtime_error("Another benchmark is already running.");
        if (!ReadyToRun(cancel)) {
            report.cancelled = true;
            return report;
        }
        if (!ValidGameRefreshHz(q.target_hz) || q.seconds < (adaptive ? 30u : 90u) || q.seconds > 300 ||
            q.display_hz < 30 || q.display_hz > 360)
            throw std::runtime_error("Invalid benchmark duration or target refresh rate.");
        progress("Target: " + std::to_string(q.target_hz) + " FPS with at least 13.8% reserve. Checking benchmark save and runtime.");
        const auto manifest = Json::parse(Read(q.package / "manifest.json"));
        const auto runtime_json = q.package / "runtime.json";
        const auto mock = q.package / "benchmark_xr.dll";
        if (FileHash(mock) != manifest.at("runtime_sha256").get<std::string>())
            throw std::runtime_error("Benchmark test runtime failed integrity verification.");
        const auto startup=manifest.value("startup_navigation",std::string("timed"));
        const bool presentation_startup=UsePresentationStartup(manifest,mock);
        const auto runtime_manifest = Json::parse(Read(runtime_json));
        if (runtime_manifest.at("runtime").at("library_path") != "./benchmark_xr.dll")
            throw std::runtime_error("Benchmark runtime manifest contains an unexpected library.");
        const auto game = GameExecutable(Path(q.profile.game));
        const auto support = GameSupportInfo(game);
        const auto files = ResolveGameFiles(game);
        const auto version = CheckGameBuild(files);
        const auto save_folder = SaveDataFolder(files.metadata);
        if (std::find(manifest.at("game_versions").begin(), manifest.at("game_versions").end(),
                      Json(version)) == manifest.at("game_versions").end())
            throw std::runtime_error("Benchmark save is not validated for this game version.");
        q.system = ScanSystem(q.headset, q.system);
        report.lighting_vram = BaseVrLighting(q.system) ? 0 : q.system.vram;
        report.folder =
            q.paths.root / "benchmarks" /
            (std::to_string(GetTickCount64()) + "-" + std::to_string(GetCurrentProcessId()));
        fs::create_directories(report.folder);
        Write(report.folder / "scan-owner.json", Json{{"kind", "bbvr-perf-scan"}, {"complete", false}}.dump());
        const auto runtime = Path(q.profile.runtime);
        const bool dlss = q.system.IsRtx() && DlssIncluded(runtime);
        const bool fsr4_installed = Fsr4Included(runtime);
        const auto fsr4_support = fsr4_installed ? ProbeScanFsr4(q.system) : std::nullopt;
        const bool fsr4 = fsr4_installed && fsr4_support.value_or(true);
        if (fsr4_installed && !fsr4)
            progress("Skipping FSR 4. The headset GPU lacks required Vulkan features.");
        auto candidates = Candidates(q.system, dlss, fsr4, Fsr31Included(runtime));
        if (!q.candidate_ids.empty()) {
            std::erase_if(candidates, [&](auto &c) {
                return std::find(q.candidate_ids.begin(), q.candidate_ids.end(), c.id) ==
                       q.candidate_ids.end();
            });
            if (candidates.size() != q.candidate_ids.size())
                throw std::runtime_error("Unsupported benchmark candidate requested.");
        }
        if (adaptive)
            candidates.clear();
        Json metadata{{"schema", 1},
                      {"scan_policy", ScanPolicy},
                      {"required_reserve_percent", RequiredReservePercent},
                      {"workload", "repeated-movement-melee-head-turns-v1"},
                      {"gpu", q.system.gpu},
                      {"gpu_uuid", q.system.gpu_uuid},
                      {"driver", q.system.driver},
                      {"dedicated_vram_bytes", q.system.vram},
                      {"system_ram_bytes", q.system.ram},
                      {"logical_processors", GetActiveProcessorCount(ALL_PROCESSOR_GROUPS)},
                      {"headset", q.headset.name},
                      {"eye_width", q.headset.width},
                      {"eye_height", q.headset.height},
                      {"max_eye_width", q.headset.max_width},
                      {"max_eye_height", q.headset.max_height},
                      {"target_hz", q.target_hz},
                      {"controlled_display_hz", q.display_hz},
                      {"headset_refresh_hz", q.headset.refresh_hz},
                      {"target_source", request.target_hz          ? "manual"
                                        : q.headset.refresh_hz > 0 ? "headset"
                                                                   : "90-fps-fallback"},
                      {"search", quick ? "quick-temporal-first" : adaptive ? "temporal-first-adaptive" : "fixed-matrix"},
                      {"scan_budget_seconds", quick ? QuickScanBudgetSeconds : LongScanBudgetSeconds},
                      {"runtime_sha256", FileHash(Path(q.profile.runtime))},
                      {"intel_sfx_workaround", q.profile.intel_sfx_workaround},
                      {"fixture_manifest", manifest},
                      {"startup_navigation",startup},
                      {"game", support},
                      {"scope", "Controlled movement/attack rendering estimate; fixed test FOV, "
                                "not headset/compositor or motion-quality certification"}};
        metadata["fsr4_support"] = !fsr4_installed ? "not installed" :
            !fsr4_support ? "unknown" : fsr4 ? "supported" : "unsupported";
        metadata["upscaler_files"] = Json::object();
        for (const auto *file : {"dlss/nvngx_dlss.dll", "dlss/vr_dlss_stereo.dll",
                                 "fsr4/vr_fsr4_stereo.dll", "fsr4/package.json",
                                 "fsr31/vr_fsr31_stereo.dll", "fsr31/package.json"}) {
            const auto path = Path(q.profile.runtime).parent_path() / file;
            if (fs::is_regular_file(path))
                metadata["upscaler_files"][file] = FileHash(path);
        }
        const auto fsr_assets = Path(q.profile.runtime).parent_path() / "fsr4/fsr4_shaders";
        if (fs::is_directory(fsr_assets)) {
            for (const auto &entry : fs::recursive_directory_iterator(fsr_assets)) {
                const auto rel = entry.path().lexically_relative(fsr_assets);
                NoLinks(fsr_assets, rel);
                if (entry.is_regular_file())
                    metadata["upscaler_files"]["fsr4/fsr4_shaders/" + rel.generic_string()] =
                        FileHash(entry.path());
            }
        }
        // Reuse the actual game cache, never merge independently numbered shader
        // permutations. Older/custom runtimes retain private-cache behavior.
        const auto cache_module = LoadLibraryExW(Path(q.profile.runtime).c_str(), nullptr,
                                                 DONT_RESOLVE_DLL_REFERENCES);
        bool shared_cache = cache_module && GetProcAddress(cache_module, "BbvrSharedShaderCacheV1");
        if (cache_module) FreeLibrary(cache_module);
        const auto normal_text = Read(q.paths.Config());
        // The player's frame timing (vr.ini frame_hooks: the hooks by default, 0 = 60 FPS++) and
        // picture settings are the baseline. A reduced-effects retry overrides only the private runs.
        const auto player_ini = Read(q.paths.Ini());
        report.frame_hooks = ScanFrameHooks(player_ini);
        report.native_views = q.profile.native_views;
        report.intel_sfx_workaround = q.profile.intel_sfx_workaround;
        metadata["frame_hooks"] = report.frame_hooks;
        metadata["native_views"] = report.native_views == NativeViews::Auto ? "auto" :
                                   report.native_views == NativeViews::Layers ? "layers" : "multiview";
        report.picture = PictureSettings(player_ini);
        metadata["reduced_effects"] = q.reduced_effects;
        if (q.reduced_effects)
            progress("Testing with the game's original shadows, fog and lighting.");
        const bool lighter = LighterFoveationPossible(player_ini);
        metadata["picture_settings"] = Json::object();
        for (const auto &[key, value] : report.picture)
            metadata["picture_settings"][key] = value;
        const auto normal_config = normal_text.empty() ? Json::object() : Json::parse(normal_text);
        if (normal_config.contains("Vulkan") &&
            normal_config["Vulkan"].value("pipeline_cache_archived", false)) shared_cache = false;
        const auto shared_cache_root = fs::absolute(q.paths.User() / "cache");
        metadata["shared_shader_cache"] = shared_cache;
        progress(shared_cache
            ? "Reusing the normal game shader cache; new shaders will also be available to gameplay and future scans."
            : "Using a private shader cache (runtime or archived cache does not support sharing).");
        Write(report.folder / "hardware.json", metadata.dump(2));
        progress("Verified bundled save. GPU: " + q.system.gpu + ".");
        std::vector<std::vector<Sample>> all(candidates.size());
        fs::path cache;
        // The limit the current run is measured against: the budget, or for subsequent
        // quick-scan adaptive steps and confirmation, QuickScanHardSeconds.
        double run_limit = work_limit;
        // The quick scan's next step (benchmark.cpp NextQuickCandidate), from the results so far.
        const auto next_quick = [&](bool screen = false) {
            return NextQuickCandidate(q.system, dlss, fsr4, report.results, q.target_hz,
                                      screen, Fsr31Included(runtime), &q.headset, lighter);
        };
        while (!cancel) {
            // A confirmed quick recommendation completes the search normally (only the final
            // choice is confirmed). Do not relabel it as budget-limited merely because another
            // run would not fit in the remaining time.
            if (quick) {
                const auto chosen=Recommend(report.results);
                if(chosen && report.results[*chosen].meets_target) break;
            }
            if (elapsed() >= (quick ? QuickScanHardSeconds : work_limit)) {
                report.time_limited = true;
                break;
            }
            size_t begin = adaptive ? candidates.size() : 0;
            if (adaptive) {
                size_t completed_runs = 0;
                for (const auto &samples : all)
                    completed_runs += samples.size();
                // Reserve a confirmation run before spending time on another screen.
                // A screened candidate already has its first measurement.
                const double spent = elapsed();
                const double estimated_run = completed_runs ? spent / completed_runs : 65.0;
                if(!quick && completed_runs && !CanStartLongPairs(spent,estimated_run)) {
                    report.time_limited=true;
                    break; // Do not start a new pair which is unlikely to fit.
                }
                auto next = quick ? next_quick(CanTryBalanced(spent, estimated_run, report.results))
                                  : NextCandidate(q.system, dlss, fsr4, report.results, q.target_hz,
                                                  Fsr31Included(runtime), &q.headset, lighter,
                                                  LongScanOrder(spent, estimated_run));
                if (!next)
                    break;
                if (quick && completed_runs) {
                    // Runs may use the time up to the hard limit (NextQuickCandidate keeps them
                    // few: one per adaptive step, a second only for the final choice). A new step
                    // that would leave no room for that confirmation gives way to confirming the
                    // best choice so far, so the scan still ends with a confirmed answer.
                    bool confirmation = std::any_of(report.results.begin(), report.results.end(),
                        [&](const auto &r) { return r.candidate.id == next->id && r.provisional; });
                    if (!confirmation && elapsed() + 2 * estimated_run * 1.1 > QuickScanHardSeconds)
                        if (const auto best = Recommend(report.results, true)) {
                            next = report.results[*best].candidate;
                            confirmation = true;
                        }
                    if (elapsed() + estimated_run * 1.1 > QuickScanHardSeconds) {
                        report.time_limited = true;
                        break;
                    }
                    run_limit = QuickScanHardSeconds;
                }
                if (!report.results.empty() && next->id != report.results.back().candidate.id) {
                    const auto& previous = report.results.back().candidate;
                    if (next->stereo != previous.stereo)
                        progress("Trying a different stereo mode to compare rendering cost.");
                    else if (next->graphics[2] != previous.graphics[2])
                        progress("Comparing another upscaler/rendering option.");
                    else if (next->graphics[2] && next->graphics[3] == BalancedPreset &&
                             previous.graphics[3] == ScanPreset)
                        progress("Trying Balanced at the same output resolution.");
                    else if (next->light_foveation && !previous.light_foveation)
                        progress("Trying Light foveation: a wider sharp centre.");
                    else if (next->graphics[1] > previous.graphics[1])
                        progress("Trying higher resolution to check available performance headroom.");
                    else if (next->graphics[1] < previous.graphics[1])
                        progress("Trying lower resolution to reduce rendering cost.");
                }
                const auto existing = std::find_if(candidates.begin(), candidates.end(),
                    [&](const auto &c) { return c.id == next->id; });
                if (quick && existing != candidates.end())
                    begin = size_t(existing - candidates.begin());
                else {
                    candidates.push_back(*next);
                    all.resize(candidates.size());
                }
            }
            for (unsigned repeat = 0;
                 !cancel && !report.time_limited && (repeat < (quick ? 1u : 2u) || (!quick && adaptive && repeat < 4 &&
                                            std::count_if(
                                                all.back().begin(), all.back().end(),
                                                [](const auto &s) { return s.valid; }) < 2));
                 ++repeat) {
                // Reverse the second pass to reduce systematic ordering bias.
                for (size_t index = begin; index < (quick ? begin + 1 : candidates.size()) && !cancel; ++index) {
                    const size_t i = repeat ? candidates.size() - 1 - (index - begin) : index;
                    auto &c = candidates[i];
                    c.reduced_effects = q.reduced_effects;
                    c.upscale_focus = FoveatedUpscaleAvailable(c.graphics, c.stereo)
                        ? ScanFoveatedUpscale : 0;
                    const unsigned run_number = quick ? unsigned(all[i].size()) + 1 : repeat + 1;
                    progress(quick ? (run_number == 1 ? "Screening: " : "Confirming: ") + c.label : repeat < 2 ? "Pass " + std::to_string(repeat + 1) + " of 2: " + c.label
                                        : "Retry after an invalid sample: " + c.label);
                    if (fs::space(report.folder).available < 1024ull * 1024 * 1024)
                        throw std::runtime_error("At least 1 GiB of free space is required "
                                                 "to continue benchmarking.");
                    if (FileHash(Path(q.profile.runtime)) !=
                        metadata.at("runtime_sha256").get<std::string>())
                        throw std::runtime_error(
                            "Runtime changed during the benchmark. Start a fresh scan.");
                    const auto dir = report.folder / (c.id + "-" + std::to_string(run_number));
                    run_folders.push_back(dir.filename());
                    fs::create_directory(dir);
                    Paths isolated{dir};
                    Profile p = ScanProfile(q.profile);
                    p.saves = PathText(isolated.User() / "home");
                    fs::create_directories(Path(p.saves));
                    // Prepare reads this before building the VR_S1_DRS environment entry.
                    Write(isolated.Ini(), "dynamic_resolution=0\n");
                    // A fresh portable user profile must never invoke migration of the
                    // player's saves.
                    Json users = Json::array();
                    for (int user = 0; user < 4; ++user)
                        users.push_back({{"user_id", 1000 + user},
                                         {"player_index", 1 + user},
                                         {"user_color", 1 + user},
                                         {"user_name", "Benchmark"},
                                         {"shadnet_enabled", false}});
                    Write(isolated.User() / "users.json",
                          Json{{"Users", {{"user", users}, {"commit_hash", ""}}}}.dump(2));
                    auto plan = Prepare(p, isolated, c.stereo, false, &q.system);
                    // Prepare validates a new empty home, so no redundant save backup is
                    // needed. Remove only that empty directory, then populate it from the
                    // verified fixture.
                    if (!fs::remove(Path(p.saves)))
                        throw std::runtime_error(
                            "Benchmark home was unexpectedly populated before fixture copy.");
                    CopyFixture(q.package, Path(p.saves), save_folder);
                    auto config = Json::parse(Read(isolated.Config()));
                    config["GPU"]["vblank_frequency"] = 360;
                    config["Log"] = {
                        {"enable", true}, {"filter", ""}, {"sync", true}, {"append", false}};
                    config["General"]["shad_net_enabled"] = false;
                    config["General"]["connected_to_network"] = false;
                    config["General"]["volume_slider"] = 0;
                    config["Input"]["background_controller_input"] = true;
                    // Firmware/font assets remain read-only in their normal locations.
                    const auto original_config = Read(q.paths.Config());
                    const auto original =
                        original_config.empty() ? Json::object() : Json::parse(original_config);
                    for (const auto *key : {"sys_modules_dir", "font_dir"}) {
                        auto asset = fs::absolute(q.paths.User()) /
                                     (std::string(key) == "font_dir" ? "fonts" : "sys_modules");
                        if (original.contains("General") && original["General"].contains(key) &&
                            original["General"][key].is_string() &&
                            !original["General"][key].get<std::string>().empty()) {
                            asset = fs::path(Wide(original["General"][key].get<std::string>()));
                            // Relative settings belong to the normal launch working directory,
                            // never to the benchmark child's new private directory.
                            if (asset.is_relative())
                                asset = fs::absolute(q.paths.root / asset);
                        }
                        config["General"][key] = PathText(asset.lexically_normal());
                    }
                    Write(isolated.Config(), config.dump(2));
                    Write(isolated.Ini(), ScanIni(Read(isolated.Ini()), CandidatePicture(report.picture, c), report.frame_hooks,
                                                 GraphicsText(c.graphics), c.upscale_focus, q.display_hz));
                    const auto patch = isolated.User() / "patches/bbvr_patch.xml";
                    Write(patch, UncapPatch(Read(patch)));
                    if (!shared_cache && !cache.empty())
                        CopyCache(cache, isolated.User() / "cache");
                    if(!presentation_startup)
                        Write(dir / "input.txt", "wait 20\nbutton_a 0.2\nwait 3.5\nbutton_a 0.2\n");
                    const auto w = std::max(q.headset.width[0], q.headset.width[1]);
                    const auto h = std::max(q.headset.height[0], q.headset.height[1]);
                    const auto size = std::to_wstring(w) + L"x" + std::to_wstring(h);
                    Environment(
                        plan,
                        {{L"XR_RUNTIME_JSON", runtime_json.wstring()},
                         {L"MOCKXR_BENCHMARK_STARTUP",presentation_startup?L"1":L"0"},
                         {L"MOCKXR_QUEST_FOV", L"1"},
                         {L"MOCKXR_HEAD", ScanHead}, // look left and right, dipping down and up
                         {L"MOCKXR_REC", size},
                         {L"MOCKXR_MAXRECT", std::to_wstring(q.headset.max_width) + L"x" +
                                                 std::to_wstring(q.headset.max_height)},
                         {L"MOCKXR_MAX_SWAPCHAIN", std::to_wstring(q.headset.max_width) + L"x" +
                                                       std::to_wstring(q.headset.max_height)},
                         {L"MOCKXR_DUMP_DIR", dir.wstring()},
                         {L"MOCKXR_DUMPS", L"0"},
                         {L"MOCKXR_RATES", std::to_wstring(q.display_hz)},
                         {L"BBVR_BENCHMARK", L"1"},
                         {L"BBVR_BENCHMARK_INPUT_LOCK", L"1"},
                         {L"VR_GPU_TIMING", L"1"},
                         {L"VR_GPU_TIMING_WINDOW_S", std::to_wstring(ScanSweepSeconds)},
                         {L"VR_FRAME_TIMES", L"1"},
                         {L"VR_MELEE_LOG", L"1"},
                         {L"VR_ANIM_LOG", L"1"},
                         {L"MOCKXR_GPU_UUID", Wide(q.system.gpu_uuid)},
                         {L"MOCKXR_HANDS", L"rest"},
                         {L"VR_LATENCY_GPU", L"1"}});
                    if (shared_cache)
                        Environment(plan, {{L"BBVR_SHADER_CACHE_ROOT", shared_cache_root.wstring()}});
                    Json evidence{{"candidate", c.id},
                                  {"repeat", run_number},
                                  {"exe_sha256", metadata["runtime_sha256"]},
                                  {"config_sha256", FileHash(isolated.Config())},
                                  {"ini_sha256", FileHash(isolated.Ini())},
                                  {"patch_sha256", FileHash(patch)}};
                    Write(dir / "run.json", evidence.dump(2));
                    if (!ReadyToRun(cancel))
                        break;
                    if (elapsed() >= run_limit) {
                        report.time_limited = true;
                        break;
                    }
                    progress("Loading the benchmark save automatically; warming up before measurement.");
                    if (cancel) break;
                    Child child(plan);
                    ScanProcess::Shutdown shutdown(child, unconfirmed_pid);
                    evidence["benchmark_pid"] = child.Id();
                    std::vector<Cpu> cpu;
                    const auto begin = std::chrono::steady_clock::now();
                    unsigned deadline_seconds = q.seconds;
                    // When gameplay began (the first projection): a slow PC loads later, and its
                    // run is extended so it still gets ScanGameplaySeconds of play to measure.
                    std::optional<std::chrono::steady_clock::time_point> gameplay;
                    bool activity_started=false;
                    while (!cancel && !child.Finished()) {
                        if (elapsed() >= run_limit) {
                            report.time_limited = true;
                            break;
                        }
                        const auto now = std::chrono::steady_clock::now();
                        if (!gameplay &&
                            Read(LogFile(isolated)).find("VR projection: ") != std::string::npos)
                            gameplay = now;
                        if(gameplay && !activity_started && !fs::exists(dir/"input.txt")) {
                            // Publish atomically so MockXR cannot consume a partial script.
                            Write(dir/"input.pending",ScanInput());
                            fs::rename(dir/"input.pending",dir/"input.txt");
                            activity_started=true;
                            progress("Measuring repeated movement, physical attacks and head turns.");
                        }
                        if (now - begin >= std::chrono::seconds(deadline_seconds)) {
                            const unsigned wanted = gameplay
                                ? unsigned(std::ceil(std::chrono::duration<double>(*gameplay - begin).count())) +
                                      ScanGameplaySeconds
                                : 0;
                            if (wanted > deadline_seconds && deadline_seconds < ScanRunMaxSeconds) {
                                deadline_seconds = std::min(wanted, ScanRunMaxSeconds);
                                progress("Slow start: extending this run to " +
                                         std::to_string(deadline_seconds) +
                                         " s so it measures as much play as any other.");
                            } else {
                                break; // A slow/unstable candidate cannot consume five minutes.
                            }
                        }
                        if (std::chrono::steady_clock::now() - begin >= std::chrono::seconds(adaptive ? 40 : 60)) {
                            const auto partial = Read(LogFile(isolated));
                            // Keep all warmup, sample-count, pacing and provider checks.
                            // Background CPU telemetry is evaluated on the completed range below.
                            if (Analyze(partial, q.headset, c, 0).valid && ScanActivityObserved(partial)) {
                                progress("Enough warmed-up data collected; evaluating " + c.label);
                                break;
                            }
                        }
                        const auto log = LogFile(isolated);
                        std::error_code ec;
                        const auto bytes = fs::file_size(log, ec);
                        cpu.push_back(ReadCpu(child.Process(), ec ? 0 : size_t(bytes)));
                        for (int tick = 0; tick < 20 && !cancel && !child.Finished(); ++tick)
                            std::this_thread::sleep_for(std::chrono::milliseconds(100));
                    }
                    evidence["measured_seconds"] =
                        std::chrono::duration<double>(std::chrono::steady_clock::now() - begin)
                            .count();
                    evidence["extended_for_slow_gameplay"] = deadline_seconds > q.seconds;
                    Write(dir / "run.json", evidence.dump(2));
                    const bool early = child.Finished();
                    const auto text = Read(
                        LogFile(isolated)); // Before shutdown/capture, never include their stalls.
                    shutdown.Stop();
                    if (cancel) {
                        report.cancelled = true;
                        break;
                    }
                    double other = std::numeric_limits<double>::quiet_NaN();
                    if (const auto range = SelectMeasurementRange(text)) {
                        std::vector<Cpu> tail;
                        for (auto &sample : cpu)
                            if (sample.valid && sample.log_bytes >= range->begin &&
                                sample.log_bytes <= range->end)
                                tail.push_back(sample);
                        if (tail.size() > 1) {
                            const auto &a = tail.front();
                            const auto &b = tail.back();
                            const double dt =
                                std::chrono::duration<double>(b.time - a.time).count();
                            if (dt > 0)
                                other = std::max(
                                    0.0, (b.system - a.system - b.process + a.process) / dt);
                        }
                    }
                    auto sample = Analyze(text, q.headset, c, other);
                    if(sample.valid && (!activity_started || !ScanActivityObserved(text))) {
                        sample.valid=false;
                        sample.reason="Movement and at least three physical attacks were not confirmed during measurement.";
                    }
                    const auto mock_log = Read(dir / "mockxr.log");
                    if (!q.system.gpu_uuid.empty() &&
                        (mock_log.find("ERROR: requested headset GPU unavailable") != std::string::npos ||
                         mock_log.find("ERROR: benchmark graphics binding differs") != std::string::npos)) {
                        Write(dir / "measured-log.txt", text);
                        throw std::runtime_error("The benchmark could not open the headset GPU. "
                                                 "Check the active OpenXR runtime and detect again.");
                    }
                    if (!MeasuredGpuMatches(text, q.system)) {
                        sample.valid = false;
                        sample.reason = "Could not verify the measured GPU against the headset GPU.";
                        if (!q.system.gpu_uuid.empty() &&
                            (!early || text.find("GPU_UUID: ") != std::string::npos)) {
                            Write(dir / "measured-log.txt", text);
                            throw std::runtime_error("Perf Scan could not confirm the OpenXR GPU. "
                                                     "Update the benchmark package and detect again.");
                        }
                    }
                    if (early) {
                        sample.valid = false;
                        sample.reason = "Game exited before the measurement completed.";
                    }
                    if (mock_log.find("ERROR") != std::string::npos) {
                        sample.valid = false;
                        sample.reason = "Controlled runtime reported an error.";
                    }
                    all[i].push_back(sample);
                    cache = isolated.User() / "cache";
                    Write(dir / "measured-log.txt", text);
                    auto result = Summarize(c, all[i], q.target_hz);
                    Write(dir / "result.json", ToJson(result).dump(2));
                    std::ostringstream measured;
                    measured.setf(std::ios::fixed);
                    measured.precision(1);
                    measured << c.label << ": ";
                    if(sample.fps>0) measured << sample.fps << " FPS, " << sample.gpu_ms << " ms GPU. ";
                    else measured << "No usable FPS measurement. ";
                    if(sample.input_width && sample.output_width)
                        measured << "Per eye: internal " << sample.input_width << "x" << sample.input_height
                                 << " -> output " << sample.output_width << "x" << sample.output_height << ". ";
                    if(!sample.valid) measured << "Excluded: " << sample.reason;
                    else if(!result.reliable) measured << "Valid sample; confirmation still required. " << result.reason;
                    else if(result.meets_target) measured << "Confirmed with performance headroom.";
                    else measured << result.reason;
                    progress(measured.str());
                    if (!sample.warning.empty()) progress("Warning: " + sample.warning);
                    // Each completed sample remains recoverable even if a later run fails.
                    report.results.clear();
                    for (size_t n = 0; n < candidates.size(); ++n)
                        report.results.push_back(Summarize(candidates[n], all[n], q.target_hz));
                    Json results = Json::array();
                    for (auto &r : report.results)
                        results.push_back(ToJson(r));
                    Write(report.folder / "results.json", results.dump(2));
                }
            }
            if (!quick && adaptive && !cancel && !report.results.empty() && !report.results.back().reliable)
                progress("Could not confirm this configuration after bounded retries; keeping earlier results and moving on.");
            if (!adaptive || report.time_limited)
                break;
        }
        report.cancelled = cancel.load();
        if (!report.cancelled) {
            report.recommended = Recommend(report.results);
            if (!report.recommended) report.provisional = Recommend(report.results, true);
        }
    } catch (const std::exception &e) {
        report.error = e.what();
    }
    if(report.time_limited) progress("Scan time budget reached; evaluating completed measurements.");
    report.elapsed_seconds = elapsed();
    if (!report.folder.empty()) {
        try {
            Json summary{{"schema", 1},
                         {"cancelled", report.cancelled},
                         {"time_limited", report.time_limited},
                         {"elapsed_seconds", report.elapsed_seconds},
                         {"error", report.error},
                         {"target_hz", q.target_hz},
                         {"recommended", nullptr}, {"provisional", nullptr}};
            if (report.recommended)
                summary["recommended"] = report.results[*report.recommended].candidate.id;
            if (report.provisional)
                summary["provisional"] = report.results[*report.provisional].candidate.id;
            if (unconfirmed_pid)
                summary["unconfirmed_benchmark_pid"] = unconfirmed_pid;
            Write(report.folder / "summary.json", summary.dump(2));
            // Keep report evidence; discard private saves, duplicated caches and raw logs.
            // CopyCache has finished using every private cache by this point.
            try {
                // A shutdown that could not be confirmed can leave the last
                // profile in use. Never delete or mark it safe for pruning.
                if (unconfirmed_pid) {
                    progress("Keeping the last benchmark's temporary files because shutdown was not confirmed.");
                    if (!run_folders.empty()) run_folders.pop_back();
                }
                for (const auto& run : run_folders) {
                    PreserveScanCrashes(report.folder / run);
                    RemoveScanTree(report.folder, run / "user");
                }
                if (unconfirmed_pid) return report;
                Write(report.folder / "scan-owner.json", Json{{"kind", "bbvr-perf-scan"}, {"complete", true}}.dump());
                PruneScanHistory(q.paths.root / "benchmarks", 3);
            } catch (const std::exception& e) {
                progress("Could not fully clean temporary scan files: " + std::string(e.what()));
            }
        } catch (const std::exception &e) {
            report.recommended.reset();
            report.error = "Could not save the benchmark summary: " + std::string(e.what());
        }
    }
    return report;
}
} // namespace Launcher::Benchmark
