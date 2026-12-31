// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
// LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
// changes under the same licence, and release any model trained on this file as it requires.
#include "common/shader_cache_lock.h"
#include "benchmark.h"
#include "benchmark_gpu.h"
#include "benchmark_fsr4.h"
#include "benchmark_process.h"
#include "benchmark_runtime/file_io.h"
#include <cmath>
#include <iostream>
#include <limits>
#include <sstream>
#include <thread>
using namespace Launcher;
using namespace Launcher::Benchmark;
static int checks = 0;
void Check(bool pass, const char *message) {
    ++checks;
    if (!pass)
        throw std::runtime_error(message);
}
template <class F> void Throws(F f, const char *message) {
    bool yes = false;
    try {
        f();
    } catch (...) {
        yes = true;
    }
    Check(yes, message);
}
static void TestScanGate() {
    std::atomic_bool cancel{false};
    int probes = 0, waits = 0;
    const auto pause = [&](auto delay) {
        Check(delay == std::chrono::milliseconds(100), "short scan retry interval");
        ++waits;
    };
    Check(ScanProcess::Ready(cancel, [] { return 0u; }, pause) && !waits,
          "idle scan does not wait");
    Check(ScanProcess::Ready(cancel, [&] { return ++probes < 3 ? 17u : 0u; }, pause) &&
          probes == 3 && waits == 2, "a disappearing runtime does not abort the scan");
    probes = waits = 0;
    std::string error;
    try {
        ScanProcess::Ready(cancel, [&] { return ++probes < 3 ? 17u : 42u; }, pause);
    } catch (const std::runtime_error& e) {
        error = e.what();
    }
    Check(waits == 20 && error.find("PID 42") != std::string::npos,
          "a different process still blocks after a bounded wait and is identified");
    probes = 0;
    Check(!ScanProcess::Ready(cancel, [&] { ++probes; return 42u; },
                              [&](auto) { cancel = true; }) && probes == 1,
          "cancelling while waiting prevents a launch");
    Check(!ScanProcess::Ready(cancel, [&] { ++probes; return 0u; }, pause) && probes == 1,
          "pre-cancelled scan does no work");
    cancel = false;
    Check(!ScanProcess::Ready(cancel, [&] { cancel = true; return 0u; }, pause),
          "a cancellation during the final process check still prevents launch");
    cancel = false;
    Throws([&] { ScanProcess::Ready(cancel, []() -> DWORD {
        throw std::runtime_error("snapshot failed");
    }, pause); }, "cannot treat a failed process check as idle");
}

static void TestBenchmarkShutdown(const fs::path& temp) {
    // Both are copies of this test executable. The simulated game is outside
    // the benchmark job, even though its executable name and path match.
    const auto self = ExecutableDirectory() / "benchmark_tests.exe";
    LaunchPlan plan{self, temp};
    plan.command = Quote(self.wstring()) + L" --probe-service";
    ScanProcess::Child other(plan, false);
    plan.command = Quote(self.wstring()) + L" --benchmark-headset job-test.json";
    ScanProcess::Child run(plan);
    Check(WaitForSingleObject(run.Process(), 10000) == WAIT_OBJECT_0,
          "benchmark root exits before its helper");
    const auto data = Json::parse(Read(temp / "job-test.json"));
    const auto pid = std::stoul(data.at("name").get<std::string>());
    ScanProcess::Handle helper(OpenProcess(SYNCHRONIZE, FALSE, pid));
    Check(helper.h && WaitForSingleObject(helper.h, 0) == WAIT_TIMEOUT,
          "benchmark helper is still active");
    run.Stop();
    Check(WaitForSingleObject(helper.h, 0) == WAIT_OBJECT_0, "shutdown waits for the whole job");
    run.Stop();
    Check(!other.Finished(), "stopping one run leaves the other process untouched");

    // Whether it is ended normally or fails while the game is up, a run is seen
    // closed, with its helper, before its files are judged.
    for (const bool fails : {false, true}) {
        struct RunFailed {};
        DWORD unconfirmed = 0;
        ScanProcess::Handle last;
        try {
            ScanProcess::Child child(plan);
            ScanProcess::Shutdown shutdown(child, unconfirmed);
            Check(unconfirmed == child.Id(), "a running benchmark is unconfirmed");
            Check(WaitForSingleObject(child.Process(), 10000) == WAIT_OBJECT_0,
                  "benchmark root exits before its helper");
            const auto run_data = Json::parse(Read(temp / "job-test.json"));
            last.h = OpenProcess(SYNCHRONIZE, FALSE, std::stoul(run_data.at("name").get<std::string>()));
            Check(last.h && WaitForSingleObject(last.h, 0) == WAIT_TIMEOUT,
                  "benchmark helper is still active");
            if (fails) throw RunFailed{};
            shutdown.Stop();
        } catch (const RunFailed&) {
        }
        Check(WaitForSingleObject(last.h, 0) == WAIT_OBJECT_0 && !unconfirmed,
              fails ? "a failed run is confirmed on the way out" : "a normal run is confirmed");
    }
    Check(!other.Finished(), "a failed run leaves the other process untouched");
}

// Exercise both extension spellings and every required feature without a GPU.
namespace Fsr4ProbeTest {
static const char* extension;
static int missing;
static VKAPI_ATTR VkResult VKAPI_CALL Extensions(VkPhysicalDevice, const char*, uint32_t* n,
                                                VkExtensionProperties* out) {
    *n = 1;
    if (!out) return VK_SUCCESS;
    if (!extension) return VK_INCOMPLETE;
    std::copy_n(extension, std::char_traits<char>::length(extension) + 1, out->extensionName);
    return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL Features(VkPhysicalDevice, VkPhysicalDeviceFeatures2* f) {
    auto* f11 = static_cast<VkPhysicalDeviceVulkan11Features*>(f->pNext);
    auto* f12 = static_cast<VkPhysicalDeviceVulkan12Features*>(f11->pNext);
    auto* f13 = static_cast<VkPhysicalDeviceVulkan13Features*>(f12->pNext);
    auto* d = static_cast<VkPhysicalDeviceComputeShaderDerivativesFeaturesNV*>(f13->pNext);
    f->features.shaderInt16 = missing != 1;
    f->features.shaderStorageImageExtendedFormats = missing != 2;
    f11->storageBuffer16BitAccess = missing != 3;
    f12->storageBuffer8BitAccess = missing != 4;
    f12->shaderInt8 = missing != 5;
    f12->shaderFloat16 = missing != 6;
    f13->shaderIntegerDotProduct = missing != 7;
    d->computeDerivativeGroupLinear = missing != 8;
}
static void Test() {
    const auto probe = [] {
        return Fsr4Features(VK_NULL_HANDLE, VK_API_VERSION_1_3, Extensions, Features);
    };
    for (auto name : {"VK_KHR_compute_shader_derivatives", "VK_NV_compute_shader_derivatives"}) {
        extension = name;
        for (missing = 0; missing <= 8; ++missing)
            Check(probe() == (missing == 0), "FSR 4 needs exactly the renderer's features");
    }
    extension = "VK_KHR_swapchain";
    Check(probe() == false, "missing derivatives rules out FSR 4");
    extension = nullptr;
    Check(!probe().has_value(), "incomplete extension report is inconclusive");
}
} // namespace Fsr4ProbeTest

static void TestScanGpu() {
    const std::string first = "11223344556677889900aabbccddeeff";
    const std::string second = "11223344556677889900aabbccddee00";
    SystemInfo desktop;
    desktop.gpu = "Desktop NVIDIA";
    desktop.driver = "600.00";
    desktop.nvidia = true;
    desktop.vram = 16ull << 30;
    desktop.ram = 32ull << 30;
    const Json old{{"gpu", desktop.gpu}, {"driver", desktop.driver}};
    Headset h{"Test", {2000,2000}, {2000,2000}, 4096, 4096, 90};
    ReadHeadsetGpu(Json::object(), h);
    Check(ScanSystem(h, desktop).gpu == desktop.gpu && MatchesScanGpu(old, h, desktop),
          "legacy single-GPU detection and history");
    Check(MeasuredGpuMatches("GPU_Model: Desktop NVIDIA\r\n", desktop) &&
          !MeasuredGpuMatches("GPU_Model: Desktop NVIDIA Ti\n", desktop), "exact legacy name");
    desktop.multiple_gpus = true;
    Throws([&] { ScanSystem(h, desktop); }, "ambiguous legacy scan cannot pick an arbitrary card");
    Check(!MatchesScanGpu(old, h, desktop), "ambiguous legacy result cannot be applied");

    Json probe{{"gpu_uuid", first}, {"gpu", {{"name","Integrated"}, {"vendor",0x8086},
        {"device",1}, {"driver",123}, {"vram",0}, {"integrated",true},
        {"multiview_limited",true}, {"discrete_available",true}}}};
    ReadHeadsetGpu(probe, h);
    Profile play;
    const SystemInfo single{};
    Check(NeedsLaunchProbe(play, single) && !HeadsetGpu(play, std::nullopt),
          "follow-headset launches probe and tolerate missing detection");
    std::optional<Headset> detected = h;
    Check(HeadsetGpu(play, detected) == &detected->adapter &&
              play.SelectedStereo(*HeadsetGpu(play, detected)) == StereoPreset::Dibr,
          "Auto honors the detected GPU's multiview limit");
    play.flat_screen = true;
    Check(!NeedsLaunchProbe(play, desktop) && !HeadsetGpu(play, detected),
          "flat mode ignores a previous headset and needs no OpenXR probe");
    play.flat_screen = false;
    play.follow_headset = false;
    Check(!NeedsLaunchProbe(play, single) && NeedsLaunchProbe(play, desktop) &&
              GameRefreshRate(play.follow_headset, 72, 90) == 72,
          "manual FPS stays fixed when resolving Auto on multiple GPUs");
    play.stereo = StereoChoice::Native;
    Check(!NeedsLaunchProbe(play, desktop) &&
              play.SelectedStereo(*HeadsetGpu(play, detected)) == StereoPreset::Native,
          "manual stereo stays native even on a limited card");
    auto mixed = desktop;
    mixed.gpu = "NVIDIA GeForce GTX 1080 Ti";
    mixed.mixed_vr_lighting = true;
    Check(NeedsLaunchProbe(play, mixed) && !BaseVrLighting(mixed) &&
          !BaseVrLighting(ScanSystem(h, mixed)), "do not guess GTX defaults from the desktop");
    auto gtx = h;
    gtx.adapter.nvidia = true;
    gtx.adapter.integrated = false;
    gtx.adapter.gpu = mixed.gpu;
    Check(BaseVrLighting(ScanSystem(gtx, mixed)), "confirmed GTX gets base lighting");
    play.flat_screen = true;
    Check(!NeedsLaunchProbe(play, mixed), "mixed lighting never probes in flat mode");
    play.flat_screen = false;
    detected->adapter.gpu_uuid.clear();
    Check(!HeadsetGpu(play, detected), "a partial probe cannot change Play");
    const auto selected = ScanSystem(h, desktop);
    Check(!ScanGpuError(h, desktop) && selected.gpu == "Integrated" && selected.gpu_uuid == first &&
          selected.integrated && h.discrete_available && selected.multiview_limited &&
          selected.ram == desktop.ram && !selected.vram, "headset GPU wins over desktop estimate");
    Check(ScanUpscalers(selected, true, false, false).empty() &&
          InitialScale(selected, h, 90) < InitialScale(desktop, h, 90),
          "recommendations use the selected card's vendor and memory");
    Check(MeasuredGpuMatches("GPU_UUID: " + first + "\r\n", selected) &&
          !MeasuredGpuMatches("GPU_Model: Integrated\n", selected) &&
          !MeasuredGpuMatches("GPU_UUID: " + second, selected), "verify renderer identity");
    Check(!MeasuredGpuMatches("GPU_UUID: " + first + "\nGPU_UUID: " + second, selected),
          "mixed renderer identities invalidate the run");
    Check(MeasuredGpuMatches("GPU_UUID: " + first + "\nGPU_UUID: " + first, selected),
          "repeated evidence for one renderer is consistent");
    Json hardware{{"gpu_uuid",first}, {"gpu","Integrated"}, {"driver","123"}};
    Check(MatchesScanGpu(hardware, h, desktop), "same GPU and driver");
    auto changed = h;
    changed.adapter.gpu_uuid = second;
    Check(RescanError(h, changed) && !MatchesScanGpu(hardware, changed, desktop),
          "same model with different UUID requires fresh scan");
    changed = h;
    changed.adapter.driver = "124";
    Check(!MatchesScanGpu(hardware, changed, desktop), "driver change invalidates history");
    probe.erase("gpu_uuid");
    ReadHeadsetGpu(probe, changed);
    Check(ScanGpuError(changed, desktop) && RescanError(h, changed), "probe lost its GPU UUID");
    probe["gpu_uuid"] = std::string(32,'0');
    Throws([&] { ReadHeadsetGpu(probe, changed); }, "zero UUID rejected");
    probe["gpu_uuid"] = first + "x";
    Throws([&] { ReadHeadsetGpu(probe, changed); }, "malformed UUID rejected");
    probe["gpu_uuid"] = second;
    probe["gpu"].update(Json{{"name","Dedicated"}, {"vendor",0x10de}, {"integrated",false},
                             {"vram",12ull << 30}, {"discrete_available",false}, {"multiview_limited",false}});
    ReadHeadsetGpu(probe, changed);
    detected = changed;
    play.stereo = StereoChoice::Auto;
    Check(HeadsetGpu(play, detected)->nvidia &&
              play.SelectedStereo(*HeadsetGpu(play, detected)) == StereoPreset::Native,
          "a new GPU replaces the integrated card for Auto");
    Check(ScanSystem(changed, desktop).nvidia && !changed.adapter.integrated &&
          !RescanError(changed, changed), "discrete GPU stays selected");
    changed.adapter.gpu = "NVIDIA GeForce GTX 1080 Ti";
    Check(!changed.adapter.IsRtx(), "a discrete GTX cannot use DLSS");
    changed.adapter.gpu = "NVIDIA GeForce RTX 2070 SUPER";
    Check(changed.adapter.IsRtx(), "an RTX adapter can use DLSS");
    changed.adapter.nvidia = false;
    Check(!changed.adapter.IsRtx(), "a model name alone cannot enable DLSS");
}

int main(int argc, char **argv) {
    // CPU-only fake OpenXR probe: a service it starts must outlive probe cleanup.
    if (argc > 1 && std::string_view(argv[1]) == "--probe-service") { Sleep(60000); return 0; }
    if (argc > 2 && std::string_view(argv[1]) == "--benchmark-headset") {
        wchar_t delayed[2]{};
        if(GetEnvironmentVariableW(L"BBVR_TEST_DELAY_PROBE",delayed,2)) Sleep(60000);
        const auto self = ExecutableDirectory() / "benchmark_tests.exe";
        auto command = Quote(self.wstring()) + L" --probe-service";
        STARTUPINFOW startup{sizeof(startup)}; PROCESS_INFORMATION service{};
        if (!CreateProcessW(self.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                            nullptr, nullptr, &startup, &service)) return 2;
        CloseHandle(service.hThread); CloseHandle(service.hProcess);
        Write(fs::absolute(fs::path(argv[2])), Json{{"benchmark_telemetry",1}, {"name", std::to_string(service.dwProcessId)},
              {"width",{1000,1000}}, {"height",{1000,1000}}, {"max_width",8192}, {"max_height",8192}, {"refresh_hz",90}}.dump());
        return 0;
    }
    try {
        TestScanGate();
        TestScanGpu();
        Fsr4ProbeTest::Test();
        const auto probe = ScanHeadset(ExecutableDirectory() / "benchmark_tests.exe");
        const auto service = OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE, FALSE, std::stoul(probe.name));
        const bool service_alive = service && WaitForSingleObject(service,0) == WAIT_TIMEOUT;
        if (service) { TerminateProcess(service,0); WaitForSingleObject(service,5000); CloseHandle(service); }
        Check(service_alive, "real headset probe cleanup preserves launched runtime services");
        const auto cancelled_probe = [&](bool pre_cancelled) {
            std::atomic_bool cancel{pre_cancelled};
            SetEnvironmentVariableW(L"BBVR_TEST_DELAY_PROBE",L"1");
            std::jthread timer([&] { if(!pre_cancelled) { Sleep(250); cancel=true; } });
            const auto start=std::chrono::steady_clock::now();
            bool cancelled=false;
            try { ScanHeadset(ExecutableDirectory()/"benchmark_tests.exe",&cancel); }
            catch(const std::exception& e) { cancelled=std::string(e.what())=="Headset detection cancelled."; }
            SetEnvironmentVariableW(L"BBVR_TEST_DELAY_PROBE",nullptr);
            Check(cancelled,"probe reports cancellation");
            Check(std::chrono::steady_clock::now()-start<std::chrono::seconds(3),"cancel does not wait for probe timeout");
        };
        cancelled_probe(false);
        cancelled_probe(true);
        Check(TargetRate(0, 120) == 120, "automatic target uses active headset rate");
        Check(TargetRate(0, 0) == 90 && TargetRate(0, std::nanf("")) == 90,
              "missing headset rate falls back to 90");
        Check(TargetRate(72, 120) == 72, "manual target overrides detected rate");
        {
            const Headset previous{"Quest", {1800,1800}, {1900,1900}, 4096, 4096, 90};
            auto now = previous;
            now.refresh_hz = 79.99f;
            Check(!RescanError(previous, now) && TargetRate(0, now.refresh_hz) == 80 &&
                      TargetRate(90, now.refresh_hz) == 90 && !RescanError(now, previous),
                  "rescan follows rate changes in either direction and preserves manual targets");
            now.refresh_hz = 0;
            Check(RescanError(previous, now) && !RescanError(now, now) && !RescanError(now, previous),
                  "missing rate after a known rate cannot silently select the fallback");
            Check(MatchesScanRate(0, 0) && MatchesScanRate(79.99f, 80) &&
                      !MatchesScanRate(90, 80) && !MatchesScanRate(90, 0) &&
                      !MatchesScanRate(0, 72) && !MatchesScanRate(90, 90.5f) &&
                      !MatchesScanRate(90, std::nanf("")),
                  "Apply tolerates rounding but cannot substitute an unknown or changed rate");
            now.refresh_hz = std::nanf("");
            Check(RescanError(previous, now) != nullptr, "invalid rescan rate is rejected");
            now.refresh_hz = 72;
            now.width[1]++;
            Check(RescanError(previous, now) != nullptr, "a different eye resolution still needs detection");
            now.width = previous.width;
            const Json hardware{{"eye_width", previous.width}, {"eye_height", previous.height},
                                {"max_eye_width", previous.max_width}, {"max_eye_height", previous.max_height}};
            Check(MatchesScanResolution(hardware, now), "Apply accepts unchanged headset dimensions");
            now.max_width--;
            Check(!MatchesScanResolution(hardware, now), "Apply checks the width limit even with unchanged eye sizes");
            now.max_width = previous.max_width;
            now.max_height--;
            Check(!MatchesScanResolution(hardware, now), "Apply checks the height limit too");
            now.max_height = previous.max_height;
            now.name = "Other";
            Check(RescanError(previous, now) != nullptr, "a different headset still needs detection");
        }
        Check(!UsePresentationStartup(Json::object(),"missing.dll"),"legacy package retains timed startup");
        Throws([&] { UsePresentationStartup(Json{{"startup_navigation","unknown"}},"missing.dll"); },
               "unknown startup protocol rejected");
        Throws([&] { UsePresentationStartup(Json{{"startup_navigation","presentation-v1"}},"missing.dll"); },
               "missing recovery runtime rejected");
        if(argc>=4) {
            const Json declared{{"startup_navigation","presentation-v1"}};
            Check(UsePresentationStartup(declared,Path(argv[2])),"new runtime advertises presentation startup");
            Throws([&] { UsePresentationStartup(declared,Path(argv[3])); },"old runtime cannot claim presentation startup");
            Check(!UsePresentationStartup(Json::object(),Path(argv[3])),"old runtime remains usable with legacy protocol");
        }
        SystemInfo system;
        system.nvidia = true;
        system.vram = 16ull << 30;
        auto candidates = Candidates(system, true, true);
        Check(candidates.size() == 9, "complete provider matrix");
        const auto with_fsr31 = Candidates(system, true, true, true);
        Check(with_fsr31.size() == 11 &&
                  std::count_if(with_fsr31.begin(), with_fsr31.end(),
                                [](const auto &c) { return c.graphics[2] == 3; }) == 2,
              "packaged FSR 3.1.5 adds Quality and Performance candidates");
        Check(candidates.front().id == "native-100", "native control first");
        system.nvidia = false;
        system.vram = 8ull << 30;
        auto low = Candidates(system, true, false);
        Check(low.size() == 5 && low.front().stereo == StereoPreset::Native &&
                  std::none_of(low.begin(), low.end(),
                               [](const auto &c) { return c.graphics[2] == 1; }),
              "8 GB starts in native stereo (DIBR is the player's choice); no DLSS on non-NVIDIA");
        Sample a{true, "", 120, 7, 9, 1, 12};
        a.frame_p99 = 9;
        auto r = Summarize(candidates[0], {a, a}, 90);
        Check(r.reliable && r.meets_target, "repeatable 90 Hz target has headroom");
        Check(!Summarize(candidates[0], {a}, 90).reliable, "one run cannot recommend");
        auto slow = a;
        slow.fps = 90;
        Check(!Summarize(candidates[0], {slow, slow}, 90).meets_target, "headroom required");
        auto variable = a;
        variable.fps = 150;
        Check(!Summarize(candidates[0], {a, variable}, 110).reliable,
              "reject inconsistent repeats that put the target in doubt");
        const auto spread = Summarize(candidates[0], {a, variable}, 90);
        Check(spread.reliable && spread.fps == 120,
              "inconsistent repeats far above the target count at the slower rate");
        auto tail = a;
        tail.worst_window_gpu_p99 = 12;
        Check(Summarize(candidates[0], {tail, tail}, 90).meets_target,
              "isolated GPU tail does not override steady published pacing");
        auto pacing = a;
        pacing.frame_p99 = 15;
        Check(!Summarize(candidates[0], {pacing, pacing}, 90).meets_target,
              "CPU/publish pacing misses target despite fast GPU");
        auto pressure = a;
        pressure.memory_pressure = .95;
        Check(!Summarize(candidates[0], {pressure, pressure}, 90).meets_target,
              "GPU heap budget headroom required");
        auto invalid = a;
        invalid.valid = false;
        Check(!Summarize(candidates[0], {a, invalid}, 90).reliable, "invalid repeats excluded");
        const auto provisional = Summarize(candidates[0], {a}, 90);
        Check(provisional.provisional && !provisional.reliable && provisional.fps == a.fps,
              "single run preserves measurement with provisional confidence");
        Check(!Recommend({provisional}) && Recommend({provisional}, true) == 0,
              "provisional is explicit and never confirmed");
        Check(!Recommend({Summarize(candidates[0], {pacing}, 90)}, true), "provisional requires pacing");
        Check(!Recommend({Summarize(candidates[0], {pressure}, 90)}, true), "provisional requires memory headroom");
        Check(!Recommend({Summarize(candidates[0], {invalid}, 90)}, true), "invalid cannot recommend provisionally");
        Check(!Recommend({Summarize(candidates[0], {a, variable}, 90)}, true), "inconsistent repeats cannot become provisional");
        auto lower = Summarize(candidates[2], {variable, variable}, 90);
        Check(Recommend({lower, Summarize(candidates[1], {a, a}, 90)}) == 1,
              "prefer the better picture when it meets target, not the most FPS");
        Check(Recommend({r, lower}) == 1, "but an upscaler comes before full resolution without one");
        auto near_sample = a;
        near_sample.fps = 82.8;
        near_sample.frame_p99 = 11.9;
        near_sample.worst_window_gpu_p99 = 11.9;
        auto near_result = Summarize(candidates[0], {near_sample, near_sample}, 90);
        Check(near_result.reliable && near_result.near_target && !near_result.meets_target,
              "eight percent boundary is near target without headroom");
        Check(Recommend({near_result}) == 0, "near target can be recommended");
        Check(Recommend({near_result, lower}) == 1 && Recommend({lower, near_result}) == 0,
              "headroom preferred over higher quality near target in either order");
        near_sample.fps = 82.7;
        Check(!Recommend({Summarize(candidates[0], {near_sample, near_sample}, 90)}),
              "below eight percent tolerance cannot recommend");
        near_sample.fps = 86;
        near_sample.frame_p99 = 12.1;
        Check(!Summarize(candidates[0], {near_sample, near_sample}, 90).near_target,
              "near target still requires acceptable pacing");
        near_sample.frame_p99 = 11.9;
        near_sample.memory_pressure = .95;
        Check(!Summarize(candidates[0], {near_sample, near_sample}, 90).near_target,
              "near target retains memory reserve");
        near_sample = a;
        near_sample.fps = 120 * .92;
        near_sample.frame_p99 = 8.8;
        near_sample.worst_window_gpu_p99 = 8.8;
        Check(Summarize(candidates[0], {near_sample, near_sample}, 120).near_target,
              "tolerance scales with headset target");
        Check(!r.near_target && ToJson(near_result).at("target_tolerance_percent") == 8,
              "headroom and near target are distinct and report tolerance");
        {
            Check(std::string_view(Stability(r)) == "Excellent" &&
                      std::string_view(Stability(near_result)) == "Limited" &&
                      std::string_view(Stability(provisional)) == "Unconfirmed",
                  "a single run never gets a confirmed stability grade");
            auto hitch = a;
            hitch.frame_times.assign(3000, 8.0);
            hitch.frame_p99 = 8;
            for (size_t i = 0; i < hitch.frame_times.size(); i += 600)
                hitch.frame_times[i] = 90;
            const auto hitched = Summarize(candidates[0], {a, hitch}, 90);
            Check(hitched.meets_target && std::string_view(Stability(hitched)) == "Good" &&
                      ToJson(hitched).at("long_hitch") == true,
                  "90 ms hitches hidden by p99 affect the grade only");
            hitch.valid = false;
            Check(std::string_view(Stability(Summarize(candidates[0], {a, a, hitch}, 90))) == "Excellent",
                  "an excluded hitch cannot spoil the grade");
            auto modest = a;
            modest.fps = 105;
            Check(std::string_view(Stability(Summarize(candidates[0], {modest, modest}, 90))) == "Good",
                  "passes the required reserve without the extra margin");
            auto eighties = a;
            eighties.fps = 94;
            eighties.frame_p99 = 12;
            eighties.peak_device_heap_mib = 4096;
            auto excluded = invalid;
            excluded.frame_p99 = 190;
            excluded.peak_device_heap_mib = 14500;
            excluded.memory_pressure = 1;
            const auto estimate = Summarize(candidates[0], {eighties, excluded, eighties}, 90);
            Check(Peaks(estimate).frame_p99 == 12 && Peaks(estimate).memory_mib == 4096 &&
                      estimate.suggested_hz == 80 && estimate.target_hz == 90 && estimate.near_target &&
                      ToJson(estimate).at("suggested_hz") == 80,
                  "exclude bad runs from peaks and suggest the highest lower rate without changing the target");
            Check(estimate.reason.find("FPS") != std::string::npos &&
                      estimate.reason.find("unevenly") != std::string::npos &&
                      estimate.reason.find("video memory") == std::string::npos,
                  "explain exactly which checks failed");
            auto gpu = a;
            gpu.gpu_ms = 11.5;
            const auto gpu_result = Summarize(candidates[0], {gpu, gpu}, 90);
            Check(gpu_result.suggested_hz == 72 && gpu_result.reason.find("GPU") != std::string::npos &&
                      gpu_result.reason.find("FPS") == std::string::npos,
                  "GPU time can rule out 80 Hz even with enough game FPS");
            const auto vram = Summarize(candidates[0], {pressure, pressure}, 90);
            Check(!vram.suggested_hz && vram.reason.find("video memory") != std::string::npos &&
                      std::string_view(Stability(vram)) == "Unstable",
                  "never suggest changing refresh rate to fix memory pressure");
            Check(!Summarize(candidates[0], {eighties}, 90).suggested_hz &&
                      !Summarize(candidates[0], {eighties, variable}, 90).suggested_hz &&
                      !Summarize(candidates[0], {pacing, pacing}, 90).suggested_hz &&
                      !Summarize(candidates[0], {invalid, invalid}, 90).suggested_hz && !r.suggested_hz,
                  "no lower-rate advice for incomplete, conflicting, still choppy or passing results");
            auto burst = a;
            burst.frame_times.assign(500, 8);
            std::fill_n(burst.frame_times.begin(), 6, 18);
            Check(!Summarize(candidates[0], {a, burst}, 90).suggested_hz &&
                      Summarize(candidates[0], {a, burst}, 90).meets_target &&
                      !Summarize(candidates[0], {burst, burst}, 90).meets_target &&
                      !Summarize(candidates[0], {burst, burst}, 90).suggested_hz,
                  "one repeat's stutter is forgiven, one in each repeat rules out even a lower rate");
        }
        auto dips = a;
        dips.frame_times.assign(1000, 10.0);
        for (size_t i = 0; i < 1000; i += 100)
            dips.frame_times[i] = 20;
        Check(EvaluatePacing(dips, 90).acceptable &&
                  Summarize(candidates[0], {dips, dips}, 90).meets_target,
              "occasional isolated small drops are acceptable");
        for (size_t i = 0; i < 1000; i += 10)
            dips.frame_times[i] = 20;
        Check(!EvaluatePacing(dips, 90).acceptable,
              "frequent drops fail despite a good median FPS");
        dips.frame_times.assign(1000, 10.0);
        for (size_t i = 100; i < 106; ++i)
            dips.frame_times[i] = 20;
        const auto one = EvaluatePacing(dips, 90);
        Check(one.acceptable && one.stutter && one.long_bursts == 1 && one.longest_slow_ms == 120 &&
                  Summarize(candidates[0], {dips}, 90).meets_target,
              "a single 120 ms stutter does not spoil a run");
        for (size_t i = 500; i < 506; ++i)
            dips.frame_times[i] = 20;
        const auto two = EvaluatePacing(dips, 90);
        Check(!two.acceptable && !two.stutter && two.long_bursts == 2,
              "a second one does, despite low aggregate frequency");
        dips.frame_times.assign(4000, 10.0);
        dips.frame_times[100] = 250;
        Check(EvaluatePacing(dips, 90).acceptable && EvaluatePacing(dips, 90).stutter &&
                  Summarize(candidates[0], {dips, a}, 90).meets_target &&
                  !Summarize(candidates[0], {dips, dips}, 90).meets_target,
              "one short freeze is an accident, one in every run is not");
        dips.frame_times[3999] = 250; // the last frame counts too
        Check(!EvaluatePacing(dips, 90).acceptable, "two freezes in one run fail");
        dips.frame_times.assign(4000, 10.0);
        dips.frame_times[100] = 700;
        Check(!EvaluatePacing(dips, 90).acceptable && !EvaluatePacing(dips, 90).stutter,
              "a freeze over half a second is no stutter");
        dips.frame_times.assign(4000, 10.0);
        std::fill_n(dips.frame_times.begin() + 100, 100, 20.0);
        Check(!EvaluatePacing(dips, 90).acceptable, "two slow seconds in one place are not either");
        dips.frame_times.assign(1000, 10.0);
        for (size_t i = 0; i < 1000; i += 10)
            dips.frame_times[i] = 20;
        std::fill_n(dips.frame_times.begin() + 500, 6, 20.0);
        Check(!EvaluatePacing(dips, 90).acceptable, "a forgiven stutter hides no frequent drops");
        dips.frame_times.assign(1000, 11.8);
        Check(!EvaluatePacing(dips, 90).acceptable && EvaluatePacing(dips, 90 * .92).acceptable,
              "pacing uses eight percent tolerance only for near target tier");
        SystemInfo quick_system;
        quick_system.nvidia = true;
        quick_system.vram = 16ull << 30;
        Headset large{"large",{4000,4000},{4000,4000},8192,8192,90};
        Check(InitialScale(quick_system,large,90)==50,"large headset starts conservatively");
        Headset quest{"quest",{1840,1840},{2016,2016},3680,4032,90};
        Check(InitialScale(quick_system,quest,90)==100,"moderate headset fits starting pixel budget");
        auto modest=quick_system; modest.vram=8ull<<30;
        Check(InitialScale(modest,quest,90)==70,"8 GiB seed reduces initial pixel load");
        Check(InitialScale(quick_system,quest,120)<InitialScale(quick_system,quest,90),
              "higher refresh reduces initial work");
        const auto seeded=NextQuickCandidate(modest,false,false,{},90,true,false,&quest);
        Check(seeded && seeded->id=="base-native-70","8 GiB starts native with cautious resolution");
        const auto nv_first=NextQuickCandidate(quick_system,true,true,{},90,true,true,&quest);
        Check(nv_first && nv_first->id=="upscale-1-2-100","NVIDIA scan starts with DLSS Quality");
        auto amd_first_system=modest; amd_first_system.nvidia=false;
        const auto amd_first=NextQuickCandidate(amd_first_system,true,true,{},90,true,true,&quest);
        Check(amd_first && amd_first->id=="upscale-3-2-70","AMD starts with FSR3.1.5 at conservative output");
        {
            // A driver without native stereo's multiview (a gray right eye): DIBR only, everywhere.
            auto limited=quick_system; limited.nvidia=false;
            limited.multiview_known=limited.multiview_limited=true;
            const auto quick_limited=NextQuickCandidate(limited,true,true,{},90,true,true,&quest);
            Check(quick_limited && quick_limited->stereo==StereoPreset::Dibr && quick_limited->graphics[2]==3 &&
                      quick_limited->graphics[4]==2,
                  "limited multiview: the quick scan starts in DIBR with FSR Quality");
            const auto all=Candidates(limited,true,true,true);
            Check(!all.empty() && std::none_of(all.begin(),all.end(),[](const Candidate& c){
                      return c.stereo==StereoPreset::Native;}),
                  "limited multiview: no native-stereo candidates");
            const auto thorough=NextCandidate(limited,true,true,{},90,true,&quest);
            Check(thorough && thorough->stereo==StereoPreset::Dibr && thorough->graphics[2]==3,
                  "limited multiview: the thorough scan proposes DIBR with an upscaler");
            const auto plain=NextCandidate(limited,true,true,{},90,true,nullptr);
            Check(!plain || plain->stereo==StereoPreset::Dibr,
                  "limited multiview: the fixed scan never proposes native stereo");
        }
        {
            // An AMD RX 400 to RX 5000 starts in DIBR; native stereo (layers) is still measured.
            auto older=quick_system; older.nvidia=false; older.amd=older.auto_layers=older.auto_dibr=true;
            const auto quick_older=NextQuickCandidate(older,true,true,{},90,true,true,&quest);
            Check(quick_older && quick_older->stereo==StereoPreset::Dibr,
                  "RX 400 to RX 5000: the quick scan starts in DIBR");
            const auto all=Candidates(older,true,true,true);
            Check(!all.empty() && all.front().stereo==StereoPreset::Dibr &&
                      std::any_of(all.begin(),all.end(),[](const Candidate& c){
                          return c.stereo==StereoPreset::Native;}),
                  "RX 400 to RX 5000: DIBR candidates first, native ones kept");
        }
        auto quick = *nv_first;
        auto high=a; high.fps=120; high.gpu_ms=7; high.frame_p99=9;
        auto small=quick; small.graphics[1]=-30; small.id="upscale-1-2-70";
        auto raised=NextQuickCandidate(quick_system,true,true,{Summarize(small,{high},90)},90,true,true);
        Check(raised && raised->id==small.id,
              "120 FPS at 70 percent holds when the next size would spend the reserve");
        auto lots=high; lots.fps=141; lots.gpu_ms=6.69;
        raised=NextQuickCandidate(quick_system,true,true,{Summarize(small,{lots},72)},72,true,true);
        Check(raised && raised->graphics[1]==-20, "recorded 72 Hz headroom predicts a conservative 80 percent output");
        {
            // 2026-10-22, RTX 5080 at 2448x2672 per eye and 72 Hz. Repeats that disagree
            // (background CPU) still count when even the slower one clears the target.
            auto fast=lots; fast.fps=153; fast.gpu_ms=6.0; fast.frame_p99=8;
            auto busy=lots; busy.fps=128; busy.gpu_ms=6.6; busy.frame_p99=10;
            const auto two=Summarize(small,{fast,busy},72);
            Check(two.reliable && two.fps==128 && two.meets_target,
                  "disagreeing repeats far above target are judged by the slower one");
            const auto doubt=Summarize(small,{fast,busy},120);
            Check(!doubt.reliable, "disagreeing repeats near the target stay unreliable");
            // Strong headroom at 70% predicts 90% while keeping the reserve, even
            // after the initial screening budget.
            const auto up=NextQuickCandidate(quick_system,true,true,{Summarize(small,{fast},72)},72,false,true);
            Check(up && up->graphics[1]==-10 && up->graphics[2]==1,
                  "153 FPS at 70% for 72 Hz predicts 90% while preserving the reserve");
            auto at90c=quick; at90c.graphics[1]=-10; at90c.id="upscale-1-2-90";
            auto ninety=lots; ninety.fps=107; ninety.gpu_ms=8.5; ninety.frame_p99=10;
            const auto then=NextQuickCandidate(quick_system,true,true,{Summarize(at90c,{ninety},72)},72,false,true);
            Check(then && then->graphics[1]==0, "90% with headroom tests 100%");
            auto tight=lots; tight.fps=75; tight.gpu_ms=12.5; tight.frame_p99=14;
            const auto done=NextQuickCandidate(quick_system,true,true,
                {Summarize(small,{fast},72),Summarize(at90c,{tight},72)},72,true,true);
            Check(!done || done->graphics[1]!=0, "no headroom at 90%: no 100% probe");
        }
        {
            // The whole quick scan as the runner drives it: one run per step, the runner's stop
            // rule and budget (59 s runs, as measured), the 2026-10-22 RTX 5080 rates.
            Headset quest3{"quest",{2448,2448},{2672,2672},4896,5344,72};
            const auto scan=[&](auto rate, double run=59) {
                std::vector<Candidate> tried;
                std::vector<std::vector<Sample>> runs;
                std::vector<Result> results;
                double elapsed=0;
                size_t total=0;
                for (int step=0; step<10; ++step) {
                    const auto chosen=Recommend(results);
                    if(chosen && results[*chosen].meets_target) break;
                    const bool screen=CanTryBalanced(elapsed,run,results);
                    auto next=NextQuickCandidate(quick_system,true,true,results,72,screen,true,&quest3);
                    if (!next) break;
                    const bool known=std::any_of(results.begin(),results.end(),
                        [&](const auto& r){return r.candidate.id==next->id && r.provisional;});
                    if (total && !known && elapsed+2*run*1.1>QuickScanHardSeconds)
                        if (const auto best=Recommend(results,true)) next=results[*best].candidate;
                    if (total && elapsed+run*1.1>QuickScanHardSeconds) break;
                    size_t i=0;
                    while (i<tried.size() && tried[i].id!=next->id) ++i;
                    if (i==tried.size()) { tried.push_back(*next); runs.emplace_back(); }
                    const int output=100+next->graphics[1];
                    auto s=lots; s.fps=rate(output); s.gpu_ms=1000.0/s.fps*.9; s.frame_p99=1000.0/s.fps+1;
                    runs[i].push_back(s);
                    elapsed+=run; ++total;
                    results.clear();
                    for (size_t k=0;k<tried.size();++k) results.push_back(Summarize(tried[k],runs[k],72));
                }
                const auto best=Recommend(results);
                return std::make_pair(best ? std::optional<Result>(results[*best]) : std::nullopt, total);
            };
            const auto [full,full_runs]=scan([](int o){ return o<=70 ? 153.0 : o<=90 ? 107.0 : 98.8; });
            Check(full && full->candidate.graphics[1]==0 && full->candidate.graphics[2]==1 && full->reliable,
                  "the scan recommends a confirmed DLSS Quality 100% for the RTX 5080");
            Check(full_runs==4, "70% -> 90% -> 100% -> confirm: four runs");
            // A jump that overshoots (100% too slow): the middle once, then confirm.
            const auto [mid,mid_runs]=scan([](int o){ return o<=70 ? 190.0 : o<=90 ? 90.0 : 70.0; });
            Check(mid && mid->candidate.graphics[1]==-10 && mid->reliable,
                  "an overshooting jump settles on a confirmed 90%");
            Check(mid_runs<=4, "the overshoot costs one run");
            // A slow PC (150 s runs): no time for a climb and its confirmation, so the passing
            // first choice is confirmed instead of ending without an answer.
            const auto [slow,slow_runs]=scan([](int o){ return o<=70 ? 153.0 : 98.8; }, 150);
            Check(slow && slow->candidate.graphics[1]==-30 && slow->reliable && slow_runs==2,
                  "long runs confirm the passing choice within the hard limit");
            // A normal one-minute run already consumes the optional screening budget.
            // A slow first result must still descend, then confirm a usable fallback.
            const auto [down,down_runs]=scan([](int o){ return o<=50 ? 90.0 : o<=60 ? 65.0 : 50.0; });
            Check(down && down->candidate.graphics[1]==-50 && down->reliable && down->meets_target,
                  "slow first run descends to 50% and confirms comfortable performance");
            Check(down_runs==3, "downward recovery confirms the comfortable floor without a needless climb");
            const auto [near_choice,near_runs]=scan([](int o){ return o<=60 ? 90.0 : 68.0; });
            Check(near_choice && near_choice->meets_target && near_choice->candidate.graphics[1]==-40 && near_choice->candidate.stereo==StereoPreset::Native,
                  "a near miss takes one output step down and stays in native stereo");
            Check(near_runs==3, "one step down, then its confirmation");
            const auto [cpu_choice,cpu_runs]=scan([](int){ return 68.0; });
            Check(!cpu_choice || cpu_choice->candidate.graphics[2]!=0, "a processor limit still ends with an upscaler or no answer");
            Check(cpu_runs<=QuickScanMaxRuns, "and in time");
            const auto [unreachable,unreachable_runs]=scan([](int){ return 30.0; });
            Check(!unreachable && unreachable_runs<=QuickScanMaxRuns,
                  "unreachable target stops within the limits without recommending a slow choice");
        }
        auto at90=quick;at90.graphics[1]=-10;at90.id="upscale-1-2-90";
        auto enormous=high;enormous.fps=300;enormous.gpu_ms=2;enormous.frame_p99=4;
        const auto capped=NextQuickCandidate(quick_system,true,true,{Summarize(at90,{enormous},90)},90,true,true);
        Check(capped && capped->graphics[1]==0,"even extreme headroom cannot exceed headset output");
        auto slow_probe=a; slow_probe.fps=80; slow_probe.gpu_ms=12; slow_probe.frame_p99=13;
        auto at80=quick;at80.graphics[1]=-20;at80.id="upscale-1-2-80";
        auto next_quick=NextQuickCandidate(quick_system,true,true,{Summarize(at80,{slow_probe},90)},90,true,true);
        Check(next_quick && next_quick->graphics[1]<-20,
              "GPU shortfall lowers resolution to build the larger reserve");
        slow_probe.fps=60;slow_probe.gpu_ms=16;
        next_quick=NextQuickCandidate(quick_system,true,true,{Summarize(at80,{slow_probe},90)},90,true,true);
        // Aim at 108 FPS: straight to the predicted output (80/sqrt(1.8) -> 50%),
        // keeping Quality, rather than a preset step that could not close the gap.
        Check(next_quick && next_quick->graphics[3]==2 && next_quick->graphics[1]==-50,
              "large GPU shortfall lowers output straight to the predicted size");
        {
            // Try Balanced at the same output before dropping one step at Quality.
            auto near_pass=a; near_pass.fps=88; near_pass.gpu_ms=10.5; near_pass.frame_p99=11;
            auto at100=quick;at100.graphics[1]=0;at100.id="upscale-1-2-100";
            const auto miss=Summarize(at100,{near_pass},90);
            const auto balanced=NextQuickCandidate(quick_system,true,true,{miss},90,true,true);
            Check(balanced && balanced->id=="upscale-1-1-100" && balanced->label=="DLSS Balanced, 100% output",
                  "a small GPU miss tries Balanced without reducing output");
            const auto step=NextQuickCandidate(quick_system,true,true,
                {miss,Summarize(*balanced,{near_pass},90)},90,true,true);
            Check(step && step->graphics[1]==-10 && step->graphics[2]==1 && step->graphics[3]==2,
                  "a failed Balanced trial resumes the Quality descent");
            // That step passing with headroom is confirmed ahead of the higher-ranked near pass.
            auto roomy=a; roomy.fps=104; roomy.gpu_ms=8.5; roomy.frame_p99=10;
            const auto confirm=NextQuickCandidate(quick_system,true,true,
                {Summarize(at100,{near_pass},90),Summarize(*step,{roomy},90)},90,true,true);
            Check(confirm && confirm->id==step->id,
                  "a step with headroom is confirmed ahead of a higher-ranked near-target pass");
            // If the step fails, the near-target pass stays the fallback to confirm.
            auto failed=a; failed.fps=70; failed.gpu_ms=14; failed.frame_p99=15;
            const auto fallback=NextQuickCandidate(quick_system,true,true,
                {Summarize(at100,{near_pass},90),Summarize(*step,{failed},90)},90,true,true);
            Check(fallback && fallback->id!=at100.id, "a failed step keeps searching beyond the limited-headroom fallback");
            // Ranking: one preset step weighs as much as 10 points of output.
            Check(Rank(StereoPreset::Native,90,1,2)>Rank(StereoPreset::Native,100,1,0) &&
                      Rank(StereoPreset::Native,100,0,2)>Rank(StereoPreset::Native,100,1,1) &&
                      Rank(StereoPreset::Native,100,1,2)>Rank(StereoPreset::Native,100,0,2) &&
                      Rank(StereoPreset::Native,80,1,2)>Rank(StereoPreset::Dibr,100,0,2),
                  "rank: Quality 90% > Performance 100%, native 100% > Balanced, DLSS Quality > native");
        }
        {
            // Room to spare at 100%: Light foveation where the player's level is stronger and the
            // card has it, then 110% only with a lot left. Each is measured, then confirmed.
            auto roomy=high; roomy.fps=168; roomy.gpu_ms=5.66; roomy.frame_p99=6.9; roomy.foveation_available=true;
            const auto ask=[&](std::vector<Result> seen, bool light, int target=90, const Headset* on=nullptr) {
                return NextQuickCandidate(quick_system,true,true,seen,target,true,true,on,light);
            };
            const auto first=Summarize(quick,{roomy},90);
            const auto light=ask({first},true);
            Check(light && light->light_foveation && light->graphics==quick.graphics && light->quality>quick.quality &&
                      light->label=="DLSS Quality, 100% output, Light foveation",
                  "room at full output tries Light foveation");
            auto lit=roomy; lit.fps=158; lit.gpu_ms=6.0;
            const auto more=ask({first,Summarize(*light,{lit},90)},true);
            Check(more && more->light_foveation && more->graphics[1]==10 && more->quality>light->quality,
                  "a lot of room goes on to 110% with it");
            const auto own=ask({first},false);
            Check(own && !own->light_foveation && own->graphics[1]==10,
                  "a player on Light or Off keeps it and goes to 110%");
            auto bare=roomy; bare.foveation_available=false;
            const auto no_card=ask({Summarize(quick,{bare},90)},true);
            Check(no_card && !no_card->light_foveation, "no Light on a card without foveated rendering");
            const auto at120=ask({Summarize(quick,{roomy},120)},true,120);
            Check(at120 && at120->id==light->id, "168 FPS at 120 Hz has room for Light");
            const auto settled=ask({Summarize(quick,{roomy},120),Summarize(*light,{lit},120)},true,120);
            Check(settled && settled->id==light->id, "but not for 110%: Light is confirmed");
            auto poor=lit; poor.fps=100; poor.gpu_ms=9.8;
            const auto back=ask({first,Summarize(*light,{poor},90)},true);
            Check(back && back->id==quick.id, "Light that spends the reserve gives way to the first choice");
            Headset tight{"tight",{2000,2000},{2160,2160},2100,2300,90};
            const auto fits=ask({first},false,90,&tight);
            Check(fits && fits->id==quick.id, "no 110% on a headset whose images cannot be that big");
            // The upscaler does not run: the next one, and no upscaler only when none does.
            std::vector<Result> broken{Summarize(quick,{invalid,invalid},90)};
            for(const int expected:{3,2,0}) {
                const auto another=ask(broken,true);
                Check(another && another->graphics[2]==expected, "a missing upscaler gives way to the next");
                broken.push_back(Summarize(*another,{invalid,invalid},90));
            }
            Check(!ask(broken,true), "nothing runs: the scan ends");
            // An upscaled choice wins over full resolution without one.
            auto bare_native=quick; bare_native.graphics[2]=0; bare_native.id="base-native-100";
            bare_native.quality=Rank(StereoPreset::Native,100,0,2)+500;
            Check(Recommend({Summarize(bare_native,{roomy,roomy},90),Summarize(small,{roomy,roomy},90)})==1u,
                  "the suggestion always has an upscaler when one ran");
            // Applying it, and the report staying valid afterwards.
            const auto lit_edits=VR::Ini::ApplyEdits("foveation=1\naa_mode=fxaa\n",SettingEdits(*more,90));
            Check(VR::Ini::ValueOf(lit_edits,"foveation")=="3" && VR::Ini::ValueOf(lit_edits,"aa_mode")=="fxaa" &&
                      ParseGraphics(VR::Ini::ValueOf(lit_edits,"graphics_config"))[1]==10,
                  "Apply writes Light foveation and 110%");
            Check(!VR::Ini::ValueOf(VR::Ini::ApplyEdits("",SettingEdits(quick,90)),"foveation"),
                  "a choice without it leaves the player's foveation alone");
            Check(CandidatePicture({{"foveation","1"},{"aa_mode","fxaa"}},*more)==PictureLines{{"aa_mode","fxaa"},{"foveation","3"}} &&
                      CandidatePicture({{"foveation","1"}},quick)==PictureLines{{"foveation","1"}},
                  "it is measured with the foveation it suggests");
            for(const char* stronger:{"","foveation=-1\n","foveation=1\n","foveation=2\n","foveation=auto\n"})
                Check(LighterFoveationPossible(stronger),"Auto, On and Performance can go down to Light");
            for(const char* kept:{"foveation=0\n","foveation=3\n","foveation=off\n","foveation=light\n"})
                Check(!LighterFoveationPossible(kept),"Off and Light are kept");
            for(const char* before:{"aa_mode=fxaa\nlod_bias=-1\n","aa_mode=fxaa\nfoveation=1\nlod_bias=-1\n",
                                    "frame_overlap=0\nlod_bias=-1\n"}) {
                Profile player;
                Report done; done.picture=PictureSettings(before); done.native_views=player.native_views;
                done.frame_hooks=ScanFrameHooks(before); done.intel_sfx_workaround=player.intel_sfx_workaround;
                done.results={Summarize(quick,{roomy,roomy},90),Summarize(*more,{lit,lit},90)}; done.recommended=1;
                const auto after=VR::Ini::ApplyEdits(before,SettingEdits(*more,90));
                Check(!ScanMismatch(done,player,before) && !ScanMismatch(done,player,after),
                      "applying the suggestion does not make its own scan outdated");
                const auto tinted=VR::Ini::ApplyEdits(after,{{"color_contrast","9"},{"color_gamma","12"}});
                Check(!ScanMismatch(done,player,tinted) &&
                      ScanMismatch(done,player,VR::Ini::ApplyEdits(tinted,{{"lod_bias","0"}})),
                      "color edits after applying Light neither invalidate a scan nor hide a real change");
                Check(SettingsInUse(AppliedProfile(player,*more,90),after,*more,90) &&
                          !SettingsInUse(AppliedProfile(player,*more,90),VR::Ini::ApplyEdits(after,{{"foveation","1"}}),*more,90),
                      "in use only with its foveation");
                Check(ScanMismatch(done,player,VR::Ini::ApplyEdits(before,{{"foveation","2"}})) &&
                          ScanMismatch(done,player,VR::Ini::ApplyEdits(after,{{"lod_bias","0"}})),
                      "any other picture change still does");
                done.recommended=0;
                Check(ScanMismatch(done,player,after)!=nullptr,"a suggestion without Light is outdated by it");
                bool named=false;
                for(const auto& row:AppliedSettings(player,before,*more,90))
                    named|=row.name=="Foveated rendering" && row.value=="Light" && !row.before.empty();
                Check(named,"the applied list names the foveation change");
            }
        }
        {
            Profile player;
            const std::string before = "light_shadows=1\nlight_shadow_detail=high\nfog_banks=1\n"
                "ambient_occlusion=1\nbounce_light=1\nmoon_shafts=1\nfoveation=1\n";
            Report done;
            done.picture = PictureSettings(before);
            done.native_views = player.native_views;
            done.intel_sfx_workaround = player.intel_sfx_workaround;
            done.frame_hooks = ScanFrameHooks(before);
            auto retry = at80;
            retry.reduced_effects = retry.light_foveation = true;
            const auto trial = ScanIni("", CandidatePicture(done.picture, retry), done.frame_hooks,
                                       GraphicsText(retry.graphics), retry.upscale_focus, 90);
            const auto after = VR::Ini::ApplyEdits(before, SettingEdits(retry, 90));
            for (const auto* key : {"light_shadows", "fog_banks", "ambient_occlusion", "bounce_light"})
                Check(VR::Ini::ValueOf(trial,key) == "0" && VR::Ini::ValueOf(after,key) == "0" &&
                      VR::Ini::ValueOf(before,key) == "1", "scan and Apply use identical effect switches");
            Check(PictureSettings(trial) == PictureSettings(after) &&
                  VR::Ini::ValueOf(after,"moon_shafts") == "1" && VR::Ini::ValueOf(after,"foveation") == "3",
                  "retry preserves moon glow and combines with Light");
            Check(CandidatePicture(done.picture,at80) == done.picture &&
                  PictureSettings(VR::Ini::ApplyEdits(before,SettingEdits(at80,90))) == done.picture,
                  "ordinary scans leave the graphics rows alone");
            done.results = {Summarize(retry,{high,high},90)};
            done.recommended = 0;
            Check(ToJson(done.results[0]).at("reduced_effects") == true &&
                  !ScanMismatch(done,player,before) && !ScanMismatch(done,player,after) &&
                  SettingsInUse(AppliedProfile(player,retry,90),after,retry,90),
                  "the lighter recommendation survives Apply and is labelled in the report");
            Check(ScanMismatch(done,player,VR::Ini::ApplyEdits(after,{{"fog_banks","1"}})) &&
                  ScanMismatch(done,player,VR::Ini::ApplyEdits(after,{{"moon_shafts","0"}})),
                  "partial overrides and unrelated edits invalidate the recommendation");
        }
        auto cpu=slow_probe;cpu.fps=50;cpu.gpu_ms=5;
        next_quick=NextQuickCandidate(quick_system,true,true,{Summarize(at80,{cpu},90)},90,false,true);
        Check(next_quick && next_quick->stereo==StereoPreset::Dibr && next_quick->graphics[2]==1 && next_quick->graphics[3]==2,
              "severe CPU dominated shortfall tests DIBR, with the upscaler");
        std::vector<Result> probes{Summarize(small,{high},90)};
        next_quick=NextQuickCandidate(quick_system,true,true,probes,90,false,true);
        Check(next_quick && next_quick->id==small.id,
              "a quantized increase must preserve predicted reserve even after screening budget");
        auto failed=at80; probes.push_back(Summarize(failed,{slow_probe},90));
        next_quick=NextQuickCandidate(quick_system,true,true,probes,90,true,true);
        Check(next_quick && next_quick->id==small.id,"failed higher output returns to passing fallback");
        probes[0]=Summarize(small,{high,high},90);
        Check(!NextQuickCandidate(quick_system,true,true,probes,90,true,true),"confirmed fallback ends scan");
        probes={Summarize(quick,{high},90)};
        next_quick=NextQuickCandidate(quick_system,true,true,probes,90,true,true);
        Check(next_quick && next_quick->id==quick.id,"full output confirms immediately instead of sweeping providers");
        probes[0]=Summarize(quick,{high,high},90);
        Check(!NextQuickCandidate(quick_system,true,true,probes,90,true,true),"confirmed preferred option finishes");
        probes={Summarize(quick,{invalid},90)};
        next_quick=NextQuickCandidate(quick_system,true,true,probes,90,false,true);
        Check(next_quick && next_quick->id==quick.id,"invalid probe retries without inferring slowness after screening budget");
        probes={Summarize(small,{high,variable},110)};
        next_quick=NextQuickCandidate(quick_system,true,true,probes,110,true,true);
        Check(next_quick && (next_quick->graphics[1]<small.graphics[1] || next_quick->graphics[3]<small.graphics[3]),
              "inconsistent repeats that put the reserve in doubt drive a cheaper trial");
        probes={Summarize(small,{high,variable},90)};
        Check(!NextQuickCandidate(quick_system,true,true,probes,90,true,true),
              "inconsistent repeats far above the target confirm the choice (only a final choice "
              "gets a second run)");
        auto boundary_probe=a;boundary_probe.fps=82.8;boundary_probe.gpu_ms=11.9;boundary_probe.frame_p99=12.0;
        Check(NextQuickCandidate(quick_system,true,true,{Summarize(quick,{boundary_probe},90)},90,false,true).has_value(),"eight percent boundary continues searching for headroom");
        boundary_probe.fps=82.7;
        next_quick=NextQuickCandidate(quick_system,true,true,{Summarize(quick,{boundary_probe},90)},90,false,true);
        Check(next_quick && next_quick->id!=quick.id && (next_quick->graphics[3]<quick.graphics[3] || next_quick->graphics[1]<quick.graphics[1]),
              "below tolerance descends rather than confirming or stopping after screening budget");
        auto pressure_probe=high;pressure_probe.memory_pressure=.95;
        next_quick=NextQuickCandidate(quick_system,true,true,{Summarize(at80,{pressure_probe},90)},90,false,true);
        Check(next_quick && next_quick->graphics[1]<at80.graphics[1],"memory pressure lowers output rather than only internal preset");
        Check(CanStartLongPairs(1600,60) && !CanStartLongPairs(1700,60),
              "long scan reserves time for two runs");
        Check(!CanStartLongPairs(1785,1) && !CanStartLongPairs(0,0),
              "long scan cannot start at deadline or with invalid estimate");
        Headset big_long{"large",{2448,2448},{2672,2672},8192,8192,72};
        auto long_first=NextCandidate(quick_system,true,true,{},72,true,&big_long);
        Check(long_first && long_first->id=="upscale-1-2-70","long scan starts with preferred temporal provider");
        auto long_up=NextCandidate(quick_system,true,true,{Summarize(*long_first,{lots,lots},72)},72,true,&big_long);
        Check(long_up && long_up->graphics[1]==-20 && long_up->graphics[2]==1,"long scan raises output conservatively on headroom");
        std::vector<Result> long_history;
        for(const char* expected:{"upscale-1-2-70","upscale-3-2-70","upscale-2-2-70","dibr-1-2-70","dibr-3-2-70","dibr-2-2-70","base-native-70","base-dibr-70"}) {
            const auto c=NextCandidate(quick_system,true,true,long_history,72,true,&big_long);
            Check(c && c->id==expected,"a long scan tries every upscaler, then Simplified Rendering with them, then none");
            long_history.push_back(Summarize(*c,{invalid,invalid},72));
        }
        Check(!NextCandidate(quick_system,true,true,long_history,72,true,&big_long),"a long scan with nothing usable ends");
        {
            // A card that holds the target: the three upscalers, then the best with Light, then 110%.
            auto fine=lots; fine.fps=200; fine.gpu_ms=4.8; fine.frame_p99=6; fine.foveation_available=true;
            Headset common{"common",{2064,2064},{2208,2208},4128,4416,90};
            std::vector<Result> seen; std::string order;
            while(const auto c=NextCandidate(quick_system,true,true,seen,90,true,&common,true)) {
                order+=c->id+" ";
                Check(seen.size()<12,"a long scan ends");
                seen.push_back(Summarize(*c,{fine,fine},90));
            }
            Check(order=="upscale-1-2-90 upscale-1-2-100 upscale-3-2-100 upscale-2-2-100 "
                         "upscale-1-2-100-light upscale-1-2-110-light ",
                  "a long scan compares the upscalers, then betters the best one");
            const auto best=Recommend(seen);
            Check(best && seen[*best].candidate.id=="upscale-1-2-110-light","and suggests it");
        }
        long_history={Summarize(*long_first,{lots,lots},72),Summarize(*long_up,{slow_probe,slow_probe},72)};
        const auto bounded_long=NextCandidate(quick_system,true,true,long_history,72,true,&big_long);
        Check(bounded_long && bounded_long->graphics[2]==3,
              "long scan moves to next provider at measured resolution boundary");
        SystemInfo adaptive_system;
        adaptive_system.nvidia = true;
        adaptive_system.vram = 16ull << 30;
        std::vector<Result> history;
        auto comfortable = a;
        comfortable.worst_window_gpu_p99 = 7;
        auto next = NextCandidate(adaptive_system, true, true, history, 90);
        Check(next && next->id == "base-native-100", "search starts with unscaled base");
        auto critical = a;
        critical.fps = 50;
        std::vector<Result> fallback_history{Summarize(*next, {critical, critical}, 90)};
        auto fallback = NextCandidate(adaptive_system, true, true, fallback_history, 90);
        Check(fallback && fallback->id == "base-dibr-100",
              "severe native shortfall tests DIBR at the same output first");
        fallback_history.push_back(Summarize(*fallback, {slow, slow}, 90));
        fallback = NextCandidate(adaptive_system, true, true, fallback_history, 90);
        Check(fallback && fallback->id == "base-dibr-90",
              "DIBR base search has priority after severe native shortfall");
        fallback_history.back() =
            Summarize(fallback_history.back().candidate, {comfortable, comfortable}, 90);
        fallback = NextCandidate(adaptive_system, true, true, fallback_history, 90);
        Check(fallback && fallback->id == "base-native-90",
              "finding DIBR headroom still allows a measured native comparison");
        fallback_history.resize(1);
        fallback_history[0].reliable = false;
        fallback = NextCandidate(adaptive_system, true, true, fallback_history, 90);
        Check(fallback && fallback->id == "base-native-90",
              "unreliable low FPS does not trigger DIBR priority");
        critical.fps = 75;
        fallback_history = {Summarize(*next, {critical, critical}, 120)};
        fallback = NextCandidate(adaptive_system, true, true, fallback_history, 120);
        Check(fallback && fallback->id == "base-dibr-100",
              "DIBR priority threshold scales with target refresh rate");
        history.push_back(Summarize(*next, {slow, slow}, 90));
        next = NextCandidate(adaptive_system, true, true, history, 90);
        Check(next && next->id == "base-native-90", "base drops when headroom is missing");
        history.push_back(Summarize(*next, {comfortable, comfortable}, 90));
        next = NextCandidate(adaptive_system, true, true, history, 90);
        Check(next && next->id == "base-dibr-100", "separate DIBR base is measured");
        history.push_back(Summarize(*next, {comfortable, comfortable}, 90));
        next = NextCandidate(adaptive_system, true, true, history, 90);
        Check(next && next->id == "upscale-1-2-100", "reconstruction follows measured base budget");
        history.push_back(Summarize(*next, {slow, slow}, 90));
        next = NextCandidate(adaptive_system, true, true, history, 90);
        Check(next && next->id == "upscale-1-2-90",
              "expensive reconstruction backs down output resolution");
        Headset h{"Test", {1816, 1816}, {1968, 1968}, 4096, 4096};
        Check(!Analyze("", h, candidates[0], 0).valid, "empty log rejected");
        Check(!Analyze("", h, candidates[0], std::nan("")).valid, "unavailable load rejected");
        Check(!Analyze("", h, candidates[0], 1.6).valid,
              "background load above clean-run limit rejected");
        {
#ifndef BBVR_BENCHMARK_TEST_ROOT
#define BBVR_BENCHMARK_TEST_ROOT ".."
#endif
            const fs::path root = argc > 1 ? Path(argv[1]) : Path(BBVR_BENCHMARK_TEST_ROOT);
            auto xml = Read(root / "launcher/bbvr_patch.xml");
            Check(UncapPatch(xml) != xml, "audited private deadline transformation");
            const auto fast_patch = PatchFrameRate(xml, 120);
            Check(fast_patch.find("41C74424188988083C") != std::string::npos,
                  "120 FPS deadline is encoded in private patch");
            Check(VR::Ini::ValueOf(LaunchIni("custom_option=keep\n", StereoPreset::Native, 120),
                                   "refresh_hz") == "120",
                  "launch pacing follows selected target");
            Check(Json::parse(LaunchConfig("{}", fs::temp_directory_path(),
                                           120))["GPU"]["vblank_frequency"] == 120,
                  "vblank follows selected target");
            Throws([&] { PatchFrameRate(xml, 0); }, "invalid frame-rate patch rejected");

            Throws([&] { UncapPatch("<Patch/>"); }, "missing deadline rejected");
            Headset quest{"Meta Quest 3", {1840, 1840}, {2016, 2016}, 3680, 4032};
            const auto log = Read(root / "launcher/testdata/benchmark_native.txt");
            // Synthetic slow-game telemetry verifies the parser, not a measured performance claim.
            std::ostringstream slow_log;
            slow_log << "VR resolution: headset L 1840x2016 R 1840x2016, scale +0%, "
                        "scene/post/output 1840x2016\n"
                     << "VR projection: image 1840x2016,\n";
            for (int window = 0; window < 8; ++window) {
                slow_log << "VR gpu frame: 300 game frames: GPU busy per frame avg 25.0 / p50 25.0 "
                            "/ p99 28.0\n"
                         << "VR native stereo: 300 pairs, 1840x2016 per-eye source\n"
                         << "VR perf: game frames 30.0/s, XR frames 90.0/s; VRAM 4000/15000 MB\n"
                         << "VR frame times: 300 intervals (ms):";
                for (int frame = 0; frame < 300; ++frame)
                    slow_log << " 33.3";
                slow_log << '\n';
            }
            const auto slow_measurement = Analyze(slow_log.str(), quest, candidates[0], .2);
            Check(
                slow_measurement.valid && slow_measurement.windows == 4 &&
                    slow_measurement.fps == 30,
                "slow gameplay can be measured after real warmup without twelve trailing windows");
            Check(!Summarize(candidates[0], {slow_measurement, slow_measurement}, 90).meets_target,
                  "valid slow samples fail the target and permit searching a lower base");
            {
                // A 10 FPS PC with the scan's 5-second windows: measured after two warm-up
                // windows from five, as soon as a fast PC would be; 300-frame windows would have
                // needed eight windows of 30 s each.
                std::ostringstream timed_log;
                timed_log << "VR gpu frame: windows of 5.0 s\n"
                          << "VR resolution: headset L 1840x2016 R 1840x2016, scale +0%, "
                             "scene/post/output 1840x2016\n"
                          << "VR projection: image 1840x2016,\n";
                for (int window = 0; window < 7; ++window) {
                    timed_log << "VR gpu frame: 50 game frames: GPU busy per frame avg 80.0 / p50 80.0 "
                                 "/ p99 85.0\n"
                              << "VR native stereo: 50 pairs, 1840x2016 per-eye source\n"
                              << "VR perf: game frames 10.0/s, XR frames 90.0/s; VRAM 4000/15000 MB\n"
                              << "VR frame times: 50 intervals (ms):";
                    for (int frame = 0; frame < 50; ++frame)
                        timed_log << " 100.0";
                    timed_log << '\n';
                }
                const auto timed = Analyze(timed_log.str(), quest, candidates[0], .2);
                Check(timed.valid && timed.windows == 5 && timed.fps == 10,
                      "a very slow PC is measured from timed windows after ten seconds of warm-up");
                std::string six = "VR gpu frame: windows of 5.0 s\nVR projection: image 1840x2016,\n";
                for (int i = 0; i < 6; ++i)
                    six += "VR gpu frame: 61 game frames:\n";
                Check(!SelectMeasurementRange(six), "timed windows need two warm-up and five measured");
                six += "VR gpu frame: 58 game frames:\n";
                const auto seven = SelectMeasurementRange(six);
                Check(seven && seven->windows == 5, "seven timed windows give five measured");
            }
            std::string menu_windows;
            for (int i = 0; i < 20; ++i)
                menu_windows += "VR gpu frame: 300 game frames:\n";
            menu_windows += "VR projection: image 1840x2016,\n";
            for (int i = 0; i < 7; ++i)
                menu_windows += "VR gpu frame: 300 game frames:\n";
            Check(!SelectMeasurementRange(menu_windows),
                  "fast menu windows cannot satisfy gameplay warmup");
            const auto measured = Analyze(log, quest, candidates[0], .285);
            Check(measured.valid, "recorded native run accepted");
            const auto contaminated = Analyze(log, quest, candidates[0], 1.6);
            Check(contaminated.valid && contaminated.fps == measured.fps &&
                      contaminated.gpu_ms == measured.gpu_ms &&
                      contaminated.warning.find("CPU") != std::string::npos,
                  "background CPU activity warns without rejecting usable evidence");
            const auto unknown_cpu = Analyze(log, quest, candidates[0], std::nan(""));
            Check(unknown_cpu.valid && !unknown_cpu.warning.empty(), "missing CPU telemetry warns");
            const auto busy = Summarize(candidates[0], {contaminated, contaminated}, 90);
            Check(busy.reliable && Recommend({busy}).has_value(), "consistent busy runs can confirm");
            Check(ToJson(busy)["repeats"][0]["warning"] == contaminated.warning, "warning exported");
            Check(!Analyze(log + "\nBenchmark fatal exception: startup failure\n", quest,
                           candidates[0], .285)
                       .valid,
                  "release benchmark fatal errors reject otherwise valid evidence");
            Check(measured.input_width == 1840 && measured.input_height == 2016 &&
                      measured.output_width == 1840 && measured.output_height == 2016,
                  "recorded input/output dimensions retained");
            Check(std::abs(measured.fps - 120.2) < .01 && measured.frame_p99 == 9.9,
                  "slowest recorded throughput window and pacing parsed");
            Check(measured.memory_pressure > 0 && measured.memory_pressure < .9,
                  "recorded heap budget parsed");
            quest.width[0] = 2000;
            Check(!Analyze(log, quest, candidates[0], .285).valid, "wrong headset rejected");
            quest.width[0] = 1840;
            Check(!Analyze(log, quest, candidates[1], .285).valid,
                  "missing requested DLSS rejected");
            Check(!Analyze(log, quest, candidates[7], .285).valid,
                  "native run cannot count as DIBR");
            auto without = [&](const std::string &marker) {
                std::istringstream input(log);
                std::string line, out;
                while (std::getline(input, line))
                    if (line.find(marker) == std::string::npos)
                        out += line + "\n";
                return out;
            };
            Check(!Analyze(without("VR native stereo:"), quest, candidates[0], .285).valid,
                  "missing native evidence rejected");
            Check(!Analyze(without("VR frame times:"), quest, candidates[0], .285).valid,
                  "missing pacing evidence rejected");
            const auto temp = fs::temp_directory_path() /
                              ("bbvr-benchmark-tests-" + std::to_string(GetCurrentProcessId()));
            fs::remove_all(temp); // an earlier run's, under the same process id
            fs::create_directories(temp / "package");
            TestBenchmarkShutdown(temp);
            const auto failed_run = temp / "failed-run";
            const auto logs = failed_run / "user/log";
            fs::create_directories(logs);
            PreserveScanCrashes(failed_run);
            Check(!fs::exists(failed_run / "crash.txt"), "no fabricated Perf Scan crash");
            Write(logs / "crash.txt", "game crash");
            Write(logs / "gpu-crash.txt", "device lost");
            Write(logs / "shad_log.txt", "private log");
            Write(logs / "crash-20261230-120000.dmp", "memory dump");
            PreserveScanCrashes(failed_run);
            Check(Read(failed_run / "crash.txt") == "game crash" &&
                  Read(failed_run / "gpu-crash.txt") == "device lost" &&
                  Read(failed_run / "crash-20261230-120000.dmp") == "memory dump" &&
                  !fs::exists(failed_run / "shad_log.txt"), "only crash evidence preserved");
            Throws([&] { PreserveScanCrashes(failed_run); }, "existing evidence not replaced");
            Check(Read(logs / "crash.txt") == "game crash", "source retained on copy failure");
            Check(Common::PrepareShaderCacheDirectory(temp / "new-cache" / "game"),
                  "cache directory can be prepared recursively");
            Check(Common::PrepareShaderCacheDirectory(temp / "new-cache" / "game"),
                  "existing cache directory remains usable");
            Write(temp / "blocked-cache", "file instead of a directory");
            Check(!Common::PrepareShaderCacheDirectory(temp / "blocked-cache" / "game"),
                  "blocked cache directory fails without throwing");
            Common::ShaderCacheLock owner, contender;
            Check(owner.Acquire(temp / "package"), "shader cache owner acquires lock");
            Check(!contender.Acquire(temp / "package"), "concurrent shader cache access refused");
            owner.Release();
            Check(contender.Acquire(temp / "package"), "shader cache available after owner exits");
            contender.Release();
            Check(!owner.Acquire(temp / "missing"), "unavailable cache fails safely");
            Check(owner.Acquire(temp / "package"), "retry owner acquires lock");
            std::jthread closing_owner([&] {
                std::this_thread::sleep_for(std::chrono::milliseconds{75});
                owner.Release();
            });
            Check(contender.Acquire(temp / "package", std::chrono::seconds{2}),
                  "bounded retry acquires cache after previous owner finishes");
            closing_owner.join();
            contender.Release();
            Check(owner.Acquire(temp / "package"), "timeout owner acquires lock");
            const auto wait_start = std::chrono::steady_clock::now();
            Check(!contender.Acquire(temp / "package", std::chrono::milliseconds{100}),
                  "bounded retry refuses live owner");
            Check(std::chrono::steady_clock::now() - wait_start < std::chrono::seconds{2},
                  "busy cache retry remains bounded");
            Check(contender.LastError() == ERROR_SHARING_VIOLATION,
                  "cache reports actionable sharing error");
            owner.Release();
            const auto missing_start = std::chrono::steady_clock::now();
            Check(!owner.Acquire(temp / "missing", std::chrono::seconds{3}),
                  "missing cache fails even with retry enabled");
            Check(std::chrono::steady_clock::now() - missing_start < std::chrono::seconds{1},
                  "permanent cache error does not wait for contention timeout");

            const auto unicode = temp / fs::path(L"Jos\u00e9-\u65e5\u672c");
            fs::create_directories(unicode);
            SetEnvironmentVariableW(L"BBVR_TEST_UNICODE_PATH", unicode.c_str());
            const auto unicode_text = BenchmarkFiles::EnvironmentUtf8(L"BBVR_TEST_UNICODE_PATH");
            Check(Path(unicode_text) == unicode, "MockXR path environment preserves Unicode");
            const auto unicode_file = PathText(unicode / "input.txt");
            auto* unicode_out = BenchmarkFiles::Open(unicode_file, "wb");
            Check(unicode_out != nullptr, "MockXR writes Unicode paths");
            std::fputs("button_a 0.2", unicode_out); std::fclose(unicode_out);
            Check(Read(unicode / "input.txt") == "button_a 0.2", "Unicode output round trip");
            Check(BenchmarkFiles::Remove(unicode_file) == 0, "MockXR removes Unicode input files");
            SetEnvironmentVariableW(L"BBVR_TEST_UNICODE_PATH", nullptr);
            const auto history = temp / "scan-history";
            for (int i = 0; i < 5; ++i) {
                const auto folder = history / std::to_string(i);
                Write(folder / "scan-owner.json", Json{{"kind", "bbvr-perf-scan"}, {"complete", true}}.dump());
                fs::last_write_time(folder / "scan-owner.json", fs::file_time_type::clock::now() + std::chrono::seconds{i});
            }
            Write(history / "active/scan-owner.json", Json{{"kind", "bbvr-perf-scan"}, {"complete", false}}.dump());
            Write(history / "unknown/sentinel", "keep");
            PruneScanHistory(history, 3);
            Check(!fs::exists(history / "0") && !fs::exists(history / "1"), "old owned reports pruned");
            Check(fs::exists(history / "2") && fs::exists(history / "4"), "newest reports retained");
            Check(fs::exists(history / "active/scan-owner.json") && Read(history / "unknown/sentinel") == "keep",
                  "cleanup preserves active and unknown directories");

            Paths profile_paths{temp / "profile"};
            Profile saved;
            saved.refresh_hz = 120;
            saved.Save(profile_paths);
            Check(Profile::Load(profile_paths).refresh_hz == 120,
                  "recommended target survives profile reload");

            saved.follow_headset=false; // (a new profile follows the headset since 0.9.9)
            for(const int hz : {MinGameRefreshHz,90,120,MaxGameRefreshHz}) {
                saved.refresh_hz=hz; saved.Save(profile_paths);
                Check(Profile::Load(profile_paths).refresh_hz==hz,"supported cap survives reload");
                Check(Json::parse(LaunchConfig("",temp,hz))["GPU"]["vblank_frequency"]==hz &&
                      VR::Ini::ValueOf(LaunchIni("",StereoPreset::Native,hz),"refresh_hz")==std::to_string(hz),
                      "all selectable caps are launchable");
            }
            Check(!Profile::Load(profile_paths).follow_headset,"a fixed rate stays fixed");
            saved.follow_headset=true; saved.refresh_hz=120; saved.Save(profile_paths);
            Check(Profile::Load(profile_paths).follow_headset && Profile::Load(profile_paths).refresh_hz==120,
                  "follow mode persists without losing manual cap");
            for(const float hz : {72.0f,80.0f,89.9f,120.0f,144.0f}) {
                const int resolved=GameRefreshRate(true,120,hz);
                Check(resolved==int(std::lround(hz)),"follow resolves active runtime rate");
                Check(VR::Ini::ValueOf(LaunchIni("refresh_hz=144",StereoPreset::Native,resolved,true),"refresh_hz")=="0" &&
                      Json::parse(LaunchConfig("",temp,resolved))["GPU"]["vblank_frequency"]==resolved,
                      "follow keeps display rate while capping gameplay at detected rate");
            }
            for(const float hz : {0.0f,29.0f,300.0f,std::nanf(""),std::numeric_limits<float>::infinity()})
                Check(GameRefreshRate(true,120,hz)==90,"unavailable or unsupported refresh falls back to 90");
            Check(GameRefreshRate(false,120,72)==120,"manual mode ignores detected display rate");
            const auto valid_profile=Read(profile_paths.Profile());
            for(const int hz : {0,MinGameRefreshHz-1,MaxGameRefreshHz+1,360}) {
                saved.refresh_hz=hz;
                Throws([&] { saved.Save(profile_paths); },"invalid cap cannot be saved");
                Check(Read(profile_paths.Profile())==valid_profile,"invalid cap preserves profile");
                Throws([&] { LaunchConfig("",temp,hz); },"invalid cap rejected by game config");
                Throws([&] { LaunchIni("",StereoPreset::Native,hz); },"invalid cap rejected by VR config");
            }

            Paths apply_paths{temp / "apply"};
            Profile original_profile;
            original_profile.follow_headset=true;
            original_profile.game = "untouched-game";
            original_profile.saves = "untouched-saves";
            original_profile.Save(apply_paths);
            const std::string original_ini =
                "custom_setting=keep\nrefresh_hz=90\ndibr_eye_taa=0\nupscale_focus=3\ndynamic_resolution=1\n";
            Write(apply_paths.Ini(), original_ini);
            auto focused = candidates[1];
            focused.upscale_focus = ScanFoveatedUpscale;
            const auto applied =
                ApplySettings(apply_paths, original_profile, focused, 120, original_ini);
            const auto applied_ini = Read(apply_paths.Ini());
            Check(applied.stereo == StereoChoice::Native && applied.refresh_hz == 120 && !applied.follow_headset &&
                      VR::Ini::ValueOf(applied_ini, "graphics_config") ==
                          GraphicsText(focused.graphics) &&
                      VR::Ini::ValueOf(applied_ini, "dlss_model") == "builtin" &&
                      VR::Ini::ValueOf(applied_ini, "refresh_hz") == "120" &&
                      !VR::Ini::ValueOf(applied_ini, "aa_mode"),
                  "apply persists measured DLSS and 120 Hz, and leaves the player's anti-aliasing");
            Check(VR::Ini::ValueOf(applied_ini, "upscale_focus") == "2" &&
                      ToJson(Summarize(focused, {}, 120)).at("upscale_focus") == 2,
                  "native recommendations record and apply the measured Medium preset");
            Check(applied.game == original_profile.game &&
                      applied.saves == original_profile.saves &&
                      VR::Ini::ValueOf(applied_ini, "custom_setting") == "keep" &&
                      VR::Ini::ValueOf(applied_ini, "dynamic_resolution") == "1" &&
                      VR::Ini::ValueOf(applied_ini, "dibr_eye_taa") == "0",
                  "native apply preserves unrelated settings and DIBR TAA");
            // The scan window (2026-11-25, the user: after Apply it only asked to apply again): a
            // suggestion is in use once the saved settings hold it, and its list names each setting
            // as the launcher does, with what it was before.
            Check(!SettingsInUse(original_profile, original_ini, focused, 120) &&
                      SettingsInUse(applied, applied_ini, focused, 120) &&
                      SettingsInUse(applied, applied_ini + "custom_other=1\n", focused, 120) &&
                      SettingsInUse(applied,
                                    VR::Ini::ApplyEdits(applied_ini, {{"aa_mode", "fxaa"},
                                                                      {"light_shadow_detail", "high"},
                                                                      {"dibr_eye_taa", "0.5"}}),
                                    focused, 120),
                  "a suggestion is in use once applied, whatever unrelated or picture lines say");
            for (const VR::Ini::Edit &change :
                 {VR::Ini::Edit{"upscale_focus", "1"}, VR::Ini::Edit{"dlss_model", "K"},
                  VR::Ini::Edit{"refresh_hz", "90"},
                  VR::Ini::Edit{"graphics_config", GraphicsText(candidates[0].graphics)}})
                Check(!SettingsInUse(applied, VR::Ini::ApplyEdits(applied_ini, {change}), focused, 120),
                      "a setting the scan set, changed again, is no longer in use");
            {
                auto following = applied;
                following.follow_headset = true;
                auto simplified = applied;
                simplified.stereo = StereoChoice::Dibr;
                Check(!SettingsInUse(following, applied_ini, focused, 120) &&
                          !SettingsInUse(simplified, applied_ini, focused, 120) &&
                          !SettingsInUse(applied, applied_ini, focused, 90),
                      "another stereo or frame-rate cap is no longer in use");
            }
            Check(SettingsInUse(applied,
                                VR::Ini::ApplyEdits(applied_ini, {{"upscale_focus", std::nullopt},
                                                                  {"dlss_model", std::nullopt},
                                                                  {"aa_mode", std::nullopt},
                                                                  {"refresh_hz", "120.0"}}),
                                focused, 120),
                  "lines the file lacks are the game's defaults, and numbers match as numbers");
            const auto row = [](const std::vector<AppliedSetting> &rows, std::string_view name) {
                for (const auto &r : rows)
                    if (r.name == name)
                        return r;
                return AppliedSetting{"", "absent", "absent"};
            };
            const auto listed = AppliedSettings(original_profile, original_ini, focused, 120);
            Check(row(listed, "Stereo rendering").value == "Native stereo" &&
                      row(listed, "Stereo rendering").before == "Auto" &&
                      row(listed, "Upscaler").value == "DLSS Quality" &&
                      row(listed, "Upscaler").before == "Off" &&
                      row(listed, "Output scale").value == "100%" &&
                      row(listed, "Output scale").before.empty() &&
                      row(listed, "Foveated upscale").value == "Medium" &&
                      row(listed, "Foveated upscale").before == "Performance" &&
                      row(listed, "Game frame-rate cap").value == "120 FPS" &&
                      row(listed, "Game frame-rate cap").before == "Follow headset",
                  "the applied list names each setting, its value, and what changed");
            Check(listed.size() == 5 && row(listed, "DLSS model").name.empty() &&
                      row(listed, "DLSS 5").name.empty(),
                  "an unpinned model and an unused DLSS 5 are not listed, nor any picture setting");
            bool unchanged = true;
            for (const auto &r : AppliedSettings(applied, applied_ini, focused, 120))
                unchanged &= r.before.empty();
            Check(unchanged, "settings that already hold the suggestion list nothing as changed");
            {
                auto dlss5 = focused.graphics;
                dlss5[5] = 1;
                const auto was = VR::Ini::ApplyEdits(applied_ini, {{"graphics_config", GraphicsText(dlss5)},
                                                                   {"dlss_model", "K"}});
                const auto rows = AppliedSettings(applied, was, focused, 120);
                Check(row(rows, "DLSS 5").value == "Off" && row(rows, "DLSS 5").before == "On" &&
                          row(rows, "Upscaler").before.empty() &&
                          row(rows, "DLSS model").value == "The preset's own" &&
                          row(rows, "DLSS model").before == "K",
                      "turning DLSS 5 off and a pinned model's replacement are listed");
                const auto native = AppliedSettings(applied, applied_ini, candidates[0], 120);
                Check(row(native, "Upscaler").value == "Off" &&
                          row(native, "Upscaler").before == "DLSS Quality" &&
                          row(native, "Anti-aliasing").name.empty(),
                      "without an upscaler, the player's own anti-aliasing stays theirs, unlisted");
            }
            const auto to_dibr = AppliedSettings(applied, applied_ini, candidates[7], 90);
            Check(row(to_dibr, "Stereo rendering").value == "Simplified Rendering" &&
                      row(to_dibr, "Stereo rendering").before == "Native stereo" &&
                      row(to_dibr, "Foveated upscale").name.empty() &&
                      row(to_dibr, "Eye TAA").name.empty() &&
                      row(to_dibr, "Game frame-rate cap").before == "120 FPS",
                  "a Simplified Rendering suggestion lists neither the native-only upscale nor eye TAA");
            const auto dibr = ApplySettings(apply_paths, applied, candidates[7], 90, applied_ini);
            Check(dibr.stereo == StereoChoice::Dibr && dibr.refresh_hz == 90 &&
                      VR::Ini::ValueOf(Read(apply_paths.Ini()), "dibr_eye_taa") == "0" &&
                      VR::Ini::ValueOf(Read(apply_paths.Ini()), "upscale_focus") == "2",
                  "DIBR apply keeps the player's eye TAA and the native-only preset");
            // A scan measures with the player's own picture settings (2026-11-25, the user: "for
            // smaller settings like shadows, ao, etc - we should use what the launcher already
            // has"): the Picture tab's, the launcher's Graphics rows' and the new graphics' without
            // a row; never what the scan sets or holds still, nor the player's other settings.
            {
                const std::string player =
                    "light_shadows=1\nlight_shadow_detail=high\nfog_banks=0\nmoon_shafts=1\n"
                    "ambient_occlusion=1\nbounce_light=0\nwater_reflections=1\nwet_streets=0\n"
                    "fog_light=0\nmoon_shafts_quality=0\naa_mode=fxaa\nlod_bias=-1\nfoveation=2\n"
                    "shadows_far=reduced\ncanted_eyes=0\ndibr_eye_taa=0\nnewgfx_096_seen=1\n"
                    "skip_hidden=1\nshadows_busy=0\nframe_overlap=1\nframe_hooks_seen=1\n"
                    "graphics_config=1,10,1,2,2,0,1,100,80,85\nupscale_focus=3\ndynamic_resolution=1\n"
                    "dlss_model=K\nrefresh_hz=120\nframe_cap=auto\ngame_fps=120\nframe_hooks=0\n"
                    "body_mode=no_head\nsnap_turn_deg=45\nleft_handed=1\nmove_with=right\n";
                const auto picture = PictureSettings(player);
                const auto has = [&](const char *key, const char *value) {
                    return std::find(picture.begin(), picture.end(),
                                     std::pair<std::string, std::string>{key, value}) != picture.end();
                };
                const auto mentions = [&](const char *key) {
                    return std::any_of(picture.begin(), picture.end(),
                                       [&](const auto &line) { return line.first == key; });
                };
                Check(has("light_shadows", "1") && has("light_shadow_detail", "high") &&
                          has("fog_banks", "0") && has("moon_shafts", "1") &&
                          has("ambient_occlusion", "1") && has("bounce_light", "0") &&
                          has("water_reflections", "1") && has("wet_streets", "0") &&
                          has("fog_light", "0") && has("moon_shafts_quality", "0") &&
                          has("aa_mode", "fxaa") && has("lod_bias", "-1") && has("foveation", "2") &&
                          has("shadows_far", "reduced") && has("canted_eyes", "0") &&
                          has("skip_hidden", "1") && has("shadows_busy", "0") &&
                          has("frame_overlap", "1") && has("dibr_eye_taa", "0"),
                      "a scan carries the player's shadows, fog, AO, reflections, AA, detail and foveation");
                for (const char *key : {"graphics_config", "upscale_focus", "dynamic_resolution",
                                        "dlss_model", "refresh_hz", "frame_cap", "game_fps",
                                        "frame_hooks", "body_mode", "snap_turn_deg", "left_handed",
                                        "move_with"})
                    Check(!mentions(key), "never what the scan sets or holds still, nor play settings");
                Check(PictureSettings("").empty() && PictureSettings("custom_setting=keep\n").empty(),
                      "a picture line the file lacks stays the game's default");
                Check(PictureSettings("water_reflections=1\n").empty() &&
                          ScanFrameHooks("") && ScanFrameHooks("frame_hooks=0\n") &&
                          !ScanFrameHooks(player),
                      "the scan follows the same old-settings migrations as the game");
                Report report;
                Profile original;
                report.picture = picture;
                report.frame_hooks = ScanFrameHooks(player);
                Check(!ScanMismatch(report, original, player + "unrelated_key=1\n") &&
                          !ScanMismatch(report, original, VR::Ini::ApplyEdits(player, SettingEdits(candidates[0], 90))),
                      "applying the recommendation and unrelated settings keep the report current");
                for (const auto &edit : {VR::Ini::Edit{"fog_banks", "1"}, VR::Ini::Edit{"frame_overlap", "0"},
                                         VR::Ini::Edit{"skip_hidden", "0"}, VR::Ini::Edit{"frame_hooks", "1"}})
                    Check(ScanMismatch(report, original, VR::Ini::ApplyEdits(player, {edit})) != nullptr,
                          "picture or timing changes invalidate the report");
                for (const auto &edit : {VR::Ini::Edit{"color_contrast", "20"}, VR::Ini::Edit{"color_saturation", "-10"},
                                         VR::Ini::Edit{"color_gamma", "5"}, VR::Ini::Edit{"native_turn_warp", "0"}})
                    Check(!ScanMismatch(report, original, VR::Ini::ApplyEdits(player, {edit})),
                          "colours and a setting put back to its default keep the report current");
                Check(ScanMismatch(report, original, VR::Ini::ApplyEdits(player, {{"native_turn_warp", "1"}})) != nullptr,
                      "a setting that costs the card time invalidates the report");
                auto changed = original;
                changed.native_views = NativeViews::Layers;
                Check(ScanMismatch(report, changed, player) != nullptr, "different native eye path needs a new scan");
                changed = original;
                changed.intel_sfx_workaround = !changed.intel_sfx_workaround;
                Check(ScanMismatch(report, changed, player) != nullptr, "effect protection changes require a new scan");
                Profile flat;
                flat.flat_screen = flat.flat_first_person = flat.stream_mirror = true;
                flat.native_views = NativeViews::Layers;
                const auto scan = ScanProfile(flat);
                Check(!scan.flat_screen && !scan.flat_first_person && !scan.stream_mirror &&
                          scan.native_views == NativeViews::Layers && flat.flat_screen && flat.stream_mirror,
                      "scan privately uses VR and preserves the selected native eye path");
                for (auto stereo : {StereoPreset::Dibr, StereoPreset::Native}) {
                    const auto measured = ScanIni(LaunchIni("", stereo), picture, ScanFrameHooks(player),
                                                  GraphicsText(candidates[7].graphics), 0, 90);
                    const auto value = [&](const char *key) { return VR::Ini::ValueOf(measured, key); };
                    Check(value("frame_hooks") == "0" && value("frame_hooks_seen") == "1" &&
                              value("water_reflections") == "1" && value("newgfx_096_seen") == "1" &&
                              value("frame_overlap") == "1" && value("skip_hidden") == "1" &&
                              value("frame_cap") == "off" && value("game_fps") == "360" &&
                              value("dynamic_resolution") == "0" && value("refresh_hz") == "90" &&
                              value("late_warp") == (stereo == StereoPreset::Dibr ? "1" : "0"),
                          "scan keeps renderer settings and isolates the measurement overrides");
                    const auto normal = LaunchIni(player, stereo, 90);
                    Check(VR::Ini::ValueOf(normal, "frame_cap") == "auto" &&
                              VR::Ini::ValueOf(normal, "dynamic_resolution") == "1",
                          "normal launch retains automatic pacing and dynamic resolution");
                }
            }
            const auto before_conflict = Read(apply_paths.Profile());
            const auto actual_ini = Read(apply_paths.Ini());
            Throws([&] { ApplySettings(apply_paths, dibr, candidates[0], 120, original_ini); },
                   "apply refuses stale settings");
            Check(Read(apply_paths.Profile()) == before_conflict &&
                      Read(apply_paths.Ini()) == actual_ini,
                  "stale settings roll back the profile without changing the INI");
            for (const int provider : {1, 2, 3}) {
                for (const int preset : {0, 1, 2}) {
                    auto choice = candidates[1];
                    choice.graphics[1] = -20;
                    choice.graphics[2] = provider;
                    choice.graphics[provider == 1 ? 3 : 4] = preset;
                    const auto before = Read(apply_paths.Ini());
                    const auto selected = ApplySettings(apply_paths, Profile::Load(apply_paths),
                                                        choice, 90, before);
                    const auto launched = LaunchIni(Read(apply_paths.Ini()), choice.stereo,
                                                    selected.refresh_hz);
                    Check(ParseGraphics(VR::Ini::ValueOf(launched, "graphics_config")) == choice.graphics,
                          "normal launch retains applied provider, preset and output scale");
                    Check(VR::Ini::ValueOf(launched, "upscale_focus") == "0",
                          "a native recommendation from an older report applies its measured Off preset");
                    Check(VR::Ini::ValueOf(launched, "frame_cap") == "auto" &&
                              VR::Ini::ValueOf(launched, "refresh_hz") == "90",
                          "normal launch restores cap instead of benchmark uncapping");
                }
            }
            Write(temp / "package/manifest.json",
                  R"({"schema":1,"files":[{"path":"../outside","sha256":"bad"}]})");
            Throws([&] { CopyFixture(temp / "package", temp / "copy"); },
                   "fixture traversal rejected");
            Write(
                temp / "package/manifest.json",
                R"({"schema":1,"files":[{"path":"1000/savedata/CUSA00207/SPRJ0005/userdata0000","sha256":"bad"}]})");
            Throws([&] { CopyFixture(temp / "package", temp / "copy"); },
                   "missing/hash-invalid fixture rejected");
            const auto valid_package = temp / "valid";
            const std::string savepath = "1000/savedata/CUSA00207/SPRJ0005/userdata0000";
            Write(valid_package / "home" / savepath, "fixture-test");
            Json manifest{
                {"schema", 1},
                {"files",
                 Json::array({{{"path", savepath},
                               {"sha256", FileHash(valid_package / "home" / savepath)}}})}};
            Write(valid_package / "manifest.json", manifest.dump());
            CopyFixture(valid_package, temp / "valid-copy");
            Check(Read(temp / "valid-copy" / savepath) == "fixture-test",
                  "valid fixture copied to a fresh isolated home");
            Throws([&] { CopyFixture(valid_package, temp / "valid-copy"); },
                   "existing destination cannot be overwritten");
            // The save goes into the folder the selected game reads (SaveDataFolder): the fixture
            // was made under CUSA00207; CUSA00900 reads CUSA00900.
            CopyFixture(valid_package, temp / "us-copy", "CUSA00900");
            Check(Read(temp / "us-copy" / "1000/savedata/CUSA00900/SPRJ0005/userdata0000") ==
                          "fixture-test" &&
                      !fs::exists(temp / "us-copy" / savepath),
                  "fixture copied into the selected game's save folder");
            Throws([&] { CopyFixture(valid_package, temp / "bad-copy", "../evil00"); },
                   "a save folder that is not a title id is refused");
            Throws([&] { CopyFixture(valid_package, temp / "bad-copy", "CUSA"); },
                   "a short save folder is refused");
            Check(!fs::exists(temp / "bad-copy"), "a refused copy writes nothing");
        }
        std::cout << checks << " benchmark checks passed\n";
        return 0;
    } catch (const std::exception &e) {
        std::cerr << "FAILED: " << e.what() << "\n";
        return 1;
    }
}
