// SPDX-FileCopyrightText: 2013 Dolphin Emulator Project
// SPDX-FileCopyrightText: 2014 Citra Emulator Project
// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <cstdlib>
#include <ctime>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "core/libraries/kernel/threads/pthread.h"

#include "common/error.h"
#include "common/logging/log.h"
#include "common/thread.h"
#include "ntapi.h"
#ifdef __APPLE__
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <pthread.h>
#elif defined(_WIN32)
#include <windows.h>
#include <atomic>
#include <cstddef>
#include <cstring>
#include "video_core/native_stereo/reusable_sleep.h"
#include "common/string_util.h"
#include "common/render_cpu_layout.h"
#include "common/render_diagnostic.h"
#include "common/windows_startup.h"
#else
#if defined(__Bitrig__) || defined(__DragonFly__) || defined(__FreeBSD__) || defined(__OpenBSD__)
#include <pthread_np.h>
#else
#include <pthread.h>
#endif
#include <sched.h>
#ifdef __linux__
#include "platform/linux/core_layout.h"
#include "platform/linux/thread.h"
#endif
#endif
#ifndef _WIN32
#include <unistd.h>
#endif

#ifdef __FreeBSD__
#define cpu_set_t cpuset_t
#endif

namespace Common {

#ifdef __APPLE__

void SetCurrentThreadRealtime(const std::chrono::nanoseconds period_ns) {
    // CPU time to grant.
    const std::chrono::nanoseconds computation_ns = period_ns / 2;

    // Determine the timebase for converting time to ticks.
    struct mach_timebase_info timebase{};
    mach_timebase_info(&timebase);
    const auto ticks_per_ns =
        static_cast<double>(timebase.denom) / static_cast<double>(timebase.numer);

    const auto period_ticks =
        static_cast<u32>(static_cast<double>(period_ns.count()) * ticks_per_ns);
    const auto computation_ticks =
        static_cast<u32>(static_cast<double>(computation_ns.count()) * ticks_per_ns);

    thread_time_constraint_policy policy = {
        .period = period_ticks,
        .computation = computation_ticks,
        // Should not matter since preemptible is false, but needs to be >= computation regardless.
        .constraint = computation_ticks,
        .preemptible = false,
    };

    int ret = thread_policy_set(
        pthread_mach_thread_np(pthread_self()), THREAD_TIME_CONSTRAINT_POLICY,
        reinterpret_cast<thread_policy_t>(&policy), THREAD_TIME_CONSTRAINT_POLICY_COUNT);
    if (ret != KERN_SUCCESS) {
        LOG_ERROR(Common, "Could not set thread to real-time with period {} ns: {}",
                  period_ns.count(), ret);
    }
}

#else

void SetCurrentThreadRealtime(const std::chrono::nanoseconds period_ns) {
    // Not implemented
}

#endif

#ifdef _WIN32

void SetCurrentThreadPriority(ThreadPriority new_priority) {
    auto handle = GetCurrentThread();
    int windows_priority = 0;
    switch (new_priority) {
    case ThreadPriority::Low:
        windows_priority = THREAD_PRIORITY_BELOW_NORMAL;
        break;
    case ThreadPriority::Normal:
        windows_priority = THREAD_PRIORITY_NORMAL;
        break;
    case ThreadPriority::High:
        windows_priority = THREAD_PRIORITY_ABOVE_NORMAL;
        break;
    case ThreadPriority::VeryHigh:
        windows_priority = THREAD_PRIORITY_HIGHEST;
        break;
    case ThreadPriority::Critical:
        windows_priority = THREAD_PRIORITY_TIME_CRITICAL;
        break;
    default:
        windows_priority = THREAD_PRIORITY_NORMAL;
        break;
    }
    SetThreadPriority(handle, windows_priority);
    if (new_priority >= ThreadPriority::High) {
        // These threads pace the frame (renderer stages, recorder): never power-throttled, so a
        // hybrid CPU keeps them on its performance cores (see DisableProcessPowerThrottling).
        THREAD_POWER_THROTTLING_STATE state{};
        state.Version = THREAD_POWER_THROTTLING_CURRENT_VERSION;
        state.ControlMask = THREAD_POWER_THROTTLING_EXECUTION_SPEED;
        state.StateMask = 0;
        SetThreadInformation(handle, ThreadPowerThrottling, &state, sizeof(state));
    }
}

ProcessPowerResult DisableProcessPowerThrottling() {
#ifndef PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION
#define PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION 0x4
#endif
    PROCESS_POWER_THROTTLING_STATE state{};
    state.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    state.ControlMask =
        PROCESS_POWER_THROTTLING_EXECUTION_SPEED | PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION;
    state.StateMask = 0; // both off: full speed, timer requests honoured
    if (SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &state,
                              sizeof(state))) {
        return {true, true};
    }
    const DWORD combined_error = GetLastError();
    state.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
    if (SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &state, sizeof(state))) {
        return {true, false, combined_error};
    }
    return {false, false, combined_error, GetLastError()};
}

namespace {
// Workers publish one small result at entry. Never wait for an optional or late worker.
constexpr auto worker_count = static_cast<unsigned>(RenderWorker::Recorder) + 1;
std::array<std::atomic<WindowsStartup::Hint>, worker_count> startup_hints{};

std::string WindowsVersion() {
    using GetVersionFn = LONG(WINAPI*)(OSVERSIONINFOW*);
    const auto dll = GetModuleHandleW(L"ntdll.dll");
    const auto get = dll ? reinterpret_cast<GetVersionFn>(GetProcAddress(dll, "RtlGetVersion"))
                         : nullptr;
    OSVERSIONINFOW version{};
    version.dwOSVersionInfoSize = sizeof(version);
    if (!get || get(&version) != 0) return "unknown";
    return fmt::format("{}.{}.{}", version.dwMajorVersion, version.dwMinorVersion,
                       version.dwBuildNumber);
}

const char* ActivePowerPlan() noexcept {
    // Read the base scheme, not the Settings power-mode overlay. Never log custom names.
    const auto dll = LoadLibraryExW(L"powrprof.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!dll) return "unknown";
    using GetPlan = DWORD(WINAPI*)(HKEY, GUID**);
    const auto get = reinterpret_cast<GetPlan>(GetProcAddress(dll, "PowerGetActiveScheme"));
    GUID* plan = nullptr;
    const char* name = "unknown";
    if (get && get(nullptr, &plan) == ERROR_SUCCESS && plan) {
        // Local constants avoid a link-time dependency on the SDK GUID library.
        constexpr GUID balanced{0x381b4222, 0xf694, 0x41f0,
                                {0x96, 0x85, 0xff, 0x5b, 0xb2, 0x60, 0xdf, 0x2e}};
        constexpr GUID high{0x8c5e7fda, 0xe8bf, 0x4a96,
                            {0x9a, 0x85, 0xa6, 0xe2, 0x3a, 0x8c, 0x63, 0x5c}};
        constexpr GUID saver{0xa1841308, 0x3541, 0x4fab,
                             {0xbc, 0x81, 0xf7, 0x15, 0x56, 0xf2, 0x0b, 0x4a}};
        constexpr GUID ultimate{0xe9a42b02, 0xd5df, 0x448d,
                                {0xaa, 0x00, 0x03, 0xf1, 0x47, 0x49, 0xeb, 0x61}};
        if (*plan == balanced) name = "balanced";
        else if (*plan == high) name = "high-performance";
        else if (*plan == saver) name = "power-saver";
        else if (*plan == ultimate) name = "ultimate-performance";
        else name = "custom";
        LocalFree(plan);
    }
    FreeLibrary(dll);
    return name;
}

const char* ProcessPriority() noexcept {
    switch (GetPriorityClass(GetCurrentProcess())) {
    case IDLE_PRIORITY_CLASS: return "idle";
    case BELOW_NORMAL_PRIORITY_CLASS: return "below-normal";
    case NORMAL_PRIORITY_CLASS: return "normal";
    case ABOVE_NORMAL_PRIORITY_CLASS: return "above-normal";
    case HIGH_PRIORITY_CLASS: return "high";
    case REALTIME_PRIORITY_CLASS: return "realtime";
    default: return "unknown";
    }
}

std::string TimerProbe() {
    // Same flags as PreciseSleepUntil. Never arm this timer or change system resolution.
    const auto timer = CreateWaitableTimerExW(nullptr, nullptr,
                                              CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                              TIMER_ALL_ACCESS);
    if (!timer) return fmt::format("failed({})", GetLastError());
    CloseHandle(timer);
    return "available";
}

WindowsStartup::Cores PhysicalCores() {
    // One record per physical core, unlike CPU sets which include SMT siblings.
    using Entry = SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX;
    DWORD size{};
    GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &size);
    if (!size || size > 1024 * 1024) return {};
    std::vector<u8> bytes(size);
    if (!GetLogicalProcessorInformationEx(RelationProcessorCore,
                                         reinterpret_cast<Entry*>(bytes.data()), &size) ||
        size > bytes.size()) return {};

    WindowsStartup::Cores cores;
    for (DWORD pos = 0; pos < size;) {
        constexpr auto minimum = offsetof(Entry, Processor) + sizeof(PROCESSOR_RELATIONSHIP);
        // The union can be larger than a core record. Only read its fixed prefix.
        if (size - pos < minimum) return {};
        Entry entry{};
        std::memcpy(&entry, bytes.data() + pos, minimum);
        if (entry.Size < minimum || entry.Size > size - pos ||
            entry.Relationship != RelationProcessorCore) return {};
        cores.Add(entry.Processor.EfficiencyClass);
        pos += entry.Size;
    }
    return cores;
}

struct WorkerLayout {
    RenderCpu::Plan ids{};
    DWORD_PTR mask{};
};

const WorkerLayout& RenderLayout() {
    static const WorkerLayout layout = []() -> WorkerLayout {
        // BBVR_RENDER_L3=1 on, =0 off; unset: on only where the cores sit on more than one L3
        // and there are at least eight of them (RenderCpu::AutoEligible, below), the user
        // 2026-12-16: "set that option ON only for CPUs that would benefit from it".
        // (Only "0" turns it off: another value, or an empty one, leaves the automatic choice.)
        const char* requested = std::getenv("BBVR_RENDER_L3");
        const bool forced = requested && std::string_view(requested) == "1";
        if (requested && std::string_view(requested) == "0") return {};
        const char* any = std::getenv("VR_ANY_CORE");
        const char* reserve = std::getenv("FAST_STAGE_B_CORE_RESERVE");
        if ((any && *any == '1') || (reserve && *reserve == '0')) return {};
        HANDLE process = GetCurrentProcess();
        DWORD_PTR mask{}, system{};
        ULONG count{};
        if (GetActiveProcessorGroupCount() != 1 ||
            !GetProcessAffinityMask(process, &mask, &system) || mask != system ||
            !GetProcessDefaultCpuSets(process, nullptr, 0, &count) || count != 0) return {};

        std::array<SYSTEM_CPU_SET_INFORMATION, 64> sets{};
        std::array<RenderCpu::Cpu, 64> cpus{};
        ULONG bytes{};
        if (!GetSystemCpuSetInformation(sets.data(), sizeof(sets), &bytes, process, 0) ||
            bytes > sizeof(sets) || bytes % sizeof(sets[0]) != 0) return {};
        const std::size_t n = bytes / sizeof(sets[0]);
        DWORD_PTR seen{};
        for (std::size_t i = 0; i < n; ++i) {
            const auto& entry = sets[i];
            const auto& cpu = entry.CpuSet;
            if (entry.Size != sizeof(entry) || entry.Type != CpuSetInformation || cpu.Group ||
                cpu.Parked || cpu.Allocated || cpu.RealTime ||
                cpu.LogicalProcessorIndex >= sizeof(seen) * 8) return {};
            const auto bit = DWORD_PTR{1} << cpu.LogicalProcessorIndex;
            if (seen & bit) return {};
            seen |= bit;
            cpus[i] = {cpu.Id, cpu.CoreIndex, cpu.LastLevelCacheIndex,
                       cpu.NumaNodeIndex, cpu.EfficiencyClass};
        }
        if (seen != system) return {};
        if (!forced && !RenderCpu::AutoEligible({cpus.data(), n})) return {};
        const auto plan = RenderCpu::Choose({cpus.data(), n});
        if (!forced) {
            // (A split L3 the plan refuses: cores of two speeds, fewer than six cores, no three
            // sharing one L3. Parked cores, a 7950X3D's second chiplet in Game Mode, refuse above.)
            RENDER_DIAGNOSTIC_ONCE("{}", plan ? "Render L3: on by itself (the cores sit on more than "
                                                "one L3)"
                                              : "Render L3: the cores sit on more than one L3, but "
                                                "no usable three-core group: default placement");
        }
        return plan ? WorkerLayout{*plan, system} : WorkerLayout{};
    }();
    if (!layout.mask) {
        const char* requested = std::getenv("BBVR_RENDER_L3");
        if (requested && std::string_view(requested) == "1") {
            RENDER_DIAGNOSTIC_ONCE("Render L3: topology or affinity ineligible, using default placement");
        }
    }
    return layout;
}
} // namespace

void ReportWindowsStartup(ProcessPowerResult power) noexcept {
    try {
        SYSTEM_POWER_STATUS status{};
        const char* source = "unknown";
        if (GetSystemPowerStatus(&status)) {
            if (status.ACLineStatus == 1) source = "AC";
            if (status.ACLineStatus == 0) source = status.BatteryFlag == 128 ? "offline" : "battery";
        }
        const auto hint = [](RenderWorker worker) {
            const auto& slot = startup_hints[static_cast<unsigned>(worker)];
            return slot.load(std::memory_order_relaxed).Text();
        };
        const auto line = fmt::format(
            "Windows {} power={} plan={} priority={} EcoQoS-opt-out={} high-res-timer={} "
            "cores={} CPU-set hints [command={} stageB={} recorder={} split={}]",
            WindowsVersion(), source, ActivePowerPlan(), ProcessPriority(),
            WindowsStartup::PowerText(power), TimerProbe(), PhysicalCores().Text(),
            hint(RenderWorker::CommandProcessor), hint(RenderWorker::StageB),
            hint(RenderWorker::Recorder), hint(RenderWorker::Other));
        RenderDiagnostic::Write(line);
        LOG_BENCHMARK_INFO(Common, "{}", line);
    } catch (...) {
        // Even a failed topology allocation or formatting error must not prevent launch.
    }
}

bool RenderL3Enabled() {
    return RenderLayout().mask != 0;
}

int PreferPerformanceCores(RenderWorker worker) {
    using WindowsStartup::Hint;
    const auto record = [worker](Hint result) {
        const auto index = static_cast<unsigned>(worker);
        if (index < startup_hints.size()) {
            startup_hints[index].store(result, std::memory_order_relaxed);
        }
    };
    const bool try_layout = worker != RenderWorker::Other && RenderL3Enabled();
    if (try_layout) {
        const auto& layout = RenderLayout();
        const auto index = static_cast<unsigned>(worker) - 1;
        GROUP_AFFINITY affinity{};
        ULONG count{};
        HANDLE thread = GetCurrentThread();
        if (index < layout.ids.size() && GetThreadGroupAffinity(thread, &affinity) &&
            !affinity.Group && affinity.Mask == layout.mask &&
            GetThreadSelectedCpuSets(thread, nullptr, 0, &count) && count == 0) {
            const ULONG id = layout.ids[index];
            if (SetThreadSelectedCpuSets(thread, &id, 1)) {
                record({Hint::L3, id});
                // One startup record per opted-in worker, including in release builds.
                try {
                    RenderDiagnostic::Write(fmt::format("Render L3: {} prefers CPU set {}",
                                                        GetCurrentThreadName(), id));
                } catch (...) {}
                return 1;
            }
            record({Hint::Rejected, GetLastError()});
        } else {
            record({Hint::L3Skipped});
        }
        RENDER_DIAGNOSTIC_ONCE("Render L3: a worker has custom affinity or rejected its CPU set");
        return 0;
    }
    // The fastest cores, read once: the CPU sets with the highest efficiency class. Empty when
    // every core has the same class, so nothing is preferred.
    // VR_ANY_CORE=1: no preference, for A/B tests.
    struct Selection {
        std::vector<ULONG> ids;
        Hint unavailable{Hint::None};
    };
    static const Selection selection = [] {
        Selection result;
        if (const char* any = std::getenv("VR_ANY_CORE"); any && *any == '1') {
            result.unavailable = {Hint::Disabled};
            return result;
        }
        ULONG length = 0;
        const auto sized = GetSystemCpuSetInformation(nullptr, 0, &length, GetCurrentProcess(), 0);
        if (length == 0) {
            if (!sized) result.unavailable = {Hint::QueryFailed, GetLastError()};
            return result;
        }
        std::vector<u8> buffer(length);
        auto* const first = reinterpret_cast<SYSTEM_CPU_SET_INFORMATION*>(buffer.data());
        if (!GetSystemCpuSetInformation(first, length, &length, GetCurrentProcess(), 0)) {
            result.unavailable = {Hint::QueryFailed, GetLastError()};
            return result;
        }
        BYTE lowest = 0xff;
        BYTE highest = 0;
        for (ULONG offset = 0; offset < length;) {
            const auto* const set = reinterpret_cast<const SYSTEM_CPU_SET_INFORMATION*>(
                buffer.data() + offset);
            if (set->Type == CpuSetInformation) {
                lowest = std::min(lowest, set->CpuSet.EfficiencyClass);
                highest = std::max(highest, set->CpuSet.EfficiencyClass);
            }
            offset += set->Size;
        }
        if (lowest >= highest) {
            return result;
        }
        for (ULONG offset = 0; offset < length;) {
            const auto* const set = reinterpret_cast<const SYSTEM_CPU_SET_INFORMATION*>(
                buffer.data() + offset);
            if (set->Type == CpuSetInformation && set->CpuSet.EfficiencyClass == highest) {
                result.ids.push_back(set->CpuSet.Id);
            }
            offset += set->Size;
        }
        return result;
    }();
    const auto& fastest = selection.ids;
    if (fastest.empty()) {
        record(selection.unavailable);
        return 0;
    }
    const auto count = static_cast<ULONG>(fastest.size());
    if (!SetThreadSelectedCpuSets(GetCurrentThread(), fastest.data(), count)) {
        record({Hint::Rejected, GetLastError()});
        return 0;
    }
    record({Hint::Accepted, count});
    return static_cast<int>(fastest.size());
}

bool AccurateSleep(const std::chrono::nanoseconds duration, std::chrono::nanoseconds* remaining,
                   const bool interruptible) {
    const auto begin_sleep = std::chrono::high_resolution_clock::now();

    LARGE_INTEGER interval{
        .QuadPart = -1 * (duration.count() / 100u),
    };
    DWORD ret;
    if (ScratchSleep::Enabled()) {
        ret = ScratchSleep::Wait(interval, interruptible);
    } else {
        HANDLE timer = ::CreateWaitableTimer(NULL, TRUE, NULL);
        SetWaitableTimer(timer, &interval, 0, NULL, NULL, 0);
        ret = WaitForSingleObjectEx(timer, INFINITE, interruptible);
        ::CloseHandle(timer);
    }

    if (remaining) {
        const auto end_sleep = std::chrono::high_resolution_clock::now();
        const auto sleep_time = end_sleep - begin_sleep;
        *remaining = duration > sleep_time ? duration - sleep_time : std::chrono::nanoseconds(0);
    }
    return ret == WAIT_OBJECT_0;
}

#else

ProcessPowerResult DisableProcessPowerThrottling() {
    return {};
}

int PreferPerformanceCores(RenderWorker) {
    return 0;
}

void SetCurrentThreadPriority(ThreadPriority new_priority) {
#ifdef __linux__
    // Best effort only. Do not ask a service for elevated privileges on the frame path.
    const int level = new_priority == ThreadPriority::Low ? 5 :
                      new_priority == ThreadPriority::Normal ? 0 :
                      new_priority == ThreadPriority::High ? -5 : -10;
    Linux::SetThisThreadNice(level);
#else
    pthread_t this_thread = pthread_self();

    const auto scheduling_type = SCHED_OTHER;
    s32 max_prio = sched_get_priority_max(scheduling_type);
    s32 min_prio = sched_get_priority_min(scheduling_type);
    u32 level = std::max(static_cast<u32>(new_priority) + 1, 4U);

    struct sched_param params;
    if (max_prio > min_prio) {
        params.sched_priority = min_prio + ((max_prio - min_prio) * level) / 4;
    } else {
        params.sched_priority = min_prio - ((min_prio - max_prio) * level) / 4;
    }

    pthread_setschedparam(this_thread, scheduling_type, &params);
#endif
}

bool AccurateSleep(const std::chrono::nanoseconds duration, std::chrono::nanoseconds* remaining,
                   const bool interruptible) {
    timespec request = {
        .tv_sec = duration.count() / 1'000'000'000,
        .tv_nsec = duration.count() % 1'000'000'000,
    };
    timespec remain;
    int ret;
    while ((ret = nanosleep(&request, &remain)) < 0 && errno == EINTR) {
        if (interruptible) {
            break;
        }
        request = remain;
    }
    if (remaining) {
        *remaining = std::chrono::nanoseconds(remain.tv_sec * 1'000'000'000 + remain.tv_nsec);
    }
    return ret == 0 || errno != EINTR;
}

#endif

#ifdef _WIN32

// Sets the debugger-visible name of the current thread.
void SetCurrentThreadName(const char* name) {
    if (Libraries::Kernel::g_curthread) {
        Libraries::Kernel::g_curthread->name = name;
    }
    SetThreadDescription(GetCurrentThread(), UTF8ToUTF16W(name).data());
}

void SetThreadName(void* thread, const char* name) {
    SetThreadDescription(thread, UTF8ToUTF16W(name).data());
}

#else // !_WIN32, so must be POSIX threads

// MinGW with the POSIX threading model does not support pthread_setname_np
#if !defined(_WIN32) || defined(_MSC_VER)
void SetCurrentThreadName(const char* name) {
    if (Libraries::Kernel::g_curthread) {
        Libraries::Kernel::g_curthread->name = name;
    }
#ifdef __APPLE__
    pthread_setname_np(name);
#elif defined(__Bitrig__) || defined(__DragonFly__) || defined(__FreeBSD__) || defined(__OpenBSD__)
    pthread_set_name_np(pthread_self(), name);
#elif defined(__NetBSD__)
    pthread_setname_np(pthread_self(), "%s", (void*)name);
#elif defined(__linux__)
    Linux::PlaceThisThread(name);
    // Linux limits thread names to 15 characters and will outright reject any
    // attempt to set a longer name with ERANGE.
    std::string truncated(name, std::min(strlen(name), static_cast<std::size_t>(15)));
    if (int e = pthread_setname_np(pthread_self(), truncated.c_str())) {
        errno = e;
        LOG_ERROR(Common, "Failed to set thread name to '{}': {}", truncated, GetLastErrorMsg());
    }
#else
    pthread_setname_np(pthread_self(), name);
#endif
}

void SetThreadName(void* thread, const char* name) {
    // TODO
}
#endif

#if defined(_WIN32)
void SetCurrentThreadName(const char* name) {
    if (Libraries::Kernel::g_curthread) {
        Libraries::Kernel::g_curthread->name = name;
    }
    // Do Nothing on MinGW
}

void SetThreadName(void* thread, const char* name) {
    // Do Nothing on MinGW
}
#endif

#endif

AccurateTimer::AccurateTimer(std::chrono::nanoseconds target_interval)
    : target_interval(target_interval) {}

void AccurateTimer::Start() {
    const auto begin_sleep = std::chrono::high_resolution_clock::now();
    if (total_wait.count() > 0) {
        AccurateSleep(total_wait, nullptr, false);
    }
    start_time = std::chrono::high_resolution_clock::now();
    total_wait -= std::chrono::duration_cast<std::chrono::nanoseconds>(start_time - begin_sleep);
}

void AccurateTimer::End() {
    auto now = std::chrono::high_resolution_clock::now();
    total_wait +=
        target_interval - std::chrono::duration_cast<std::chrono::nanoseconds>(now - start_time);
}

void PreciseSleepUntil(std::chrono::steady_clock::time_point deadline,
                       std::chrono::nanoseconds spin) {
#ifdef _WIN32
    // One high-resolution timer per thread, closed when the thread ends.
    struct HighResolutionTimer {
        HANDLE handle = ::CreateWaitableTimerExW(nullptr, nullptr,
                                                 CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                                 TIMER_ALL_ACCESS);
        ~HighResolutionTimer() {
            if (handle != nullptr) {
                ::CloseHandle(handle);
            }
        }
    };
    static thread_local HighResolutionTimer high_resolution;
    const HANDLE timer = high_resolution.handle;
    auto now = std::chrono::steady_clock::now();
    if (timer != nullptr && deadline - now > spin) {
        const auto wait =
            std::chrono::duration_cast<std::chrono::nanoseconds>(deadline - now - spin).count();
        LARGE_INTEGER due{.QuadPart = -static_cast<LONGLONG>(wait / 100)};
        if (::SetWaitableTimerEx(timer, &due, 0, nullptr, nullptr, nullptr, 0)) {
            ::WaitForSingleObject(timer, INFINITE);
        }
    }
    while (std::chrono::steady_clock::now() < deadline) {
        ::YieldProcessor();
    }
#elif defined(__linux__)
    Linux::PreciseSleepUntil(deadline, spin);
#else
    std::this_thread::sleep_until(deadline);
#endif
}

u32 CurrentThreadId() {
#ifdef _WIN32
    return static_cast<u32>(::GetCurrentThreadId());
#else
    return 0;
#endif
}

std::string GetCurrentThreadName() {
    using namespace Libraries::Kernel;
    if (g_curthread && !g_curthread->name.empty()) {
        return g_curthread->name;
    }
#ifdef _WIN32
    PWSTR name = nullptr;
    if (FAILED(GetThreadDescription(GetCurrentThread(), &name)) || name == nullptr) {
        return "<unknown name>";
    }
    std::string result = Common::UTF16ToUTF8(name);
    LocalFree(name); // GetThreadDescription allocates the string
    return result;
#else
    char name[256];
    if (pthread_getname_np(pthread_self(), name, sizeof(name)) != 0) {
        return "<unknown name>";
    }
    return std::string{name};
#endif
}

} // namespace Common
