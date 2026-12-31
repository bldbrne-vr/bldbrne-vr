// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
// LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
// changes under the same licence, and release any model trained on this file as it requires.
#pragma once

#include "core.h"
#include <atomic>
#include <chrono>
#include <list>
#include <stdexcept>
#include <system_error>
#include <thread>

namespace Launcher::Benchmark::ScanProcess {
struct Handle {
    HANDLE h{};
    ~Handle() {
        if (h && h != INVALID_HANDLE_VALUE)
            CloseHandle(h);
    }
    Handle() = default;
    explicit Handle(HANDLE x) : h(x) {}
    Handle(const Handle &) = delete;
    Handle &operator=(const Handle &) = delete;
};

// Only this object has the handles from CreateProcess and the private job
// assigned before the first thread runs. A process snapshot grants no ownership.
class Child {
    Handle process, job;
    DWORD pid{};

    [[noreturn]] void Failure(const char* operation, DWORD error) const {
        throw std::system_error(int(error), std::system_category(),
            "Perf Scan could not " + std::string(operation) + " (benchmark PID " +
            std::to_string(pid) + ")");
    }

    bool Exited(DWORD timeout) const {
        const DWORD result = WaitForSingleObject(process.h, timeout);
        if (result == WAIT_OBJECT_0) return true;
        if (result == WAIT_TIMEOUT) return false;
        Failure("verify shutdown", GetLastError());
    }

    bool EmptyJob() const {
        JOBOBJECT_BASIC_ACCOUNTING_INFORMATION info{};
        if (!QueryInformationJobObject(job.h, JobObjectBasicAccountingInformation, &info,
                                       sizeof(info), nullptr))
            Failure("check its process group", GetLastError());
        return info.ActiveProcesses == 0;
    }

    // The job counts a process out a little before it has really ended and let
    // go of its files. Hold the members, so Stop can see each of them end.
    void Hold(std::list<Handle>& members) const {
        struct {
            JOBOBJECT_BASIC_PROCESS_ID_LIST list;
            ULONG_PTR more[255];
        } ids{};
        if (!QueryInformationJobObject(job.h, JobObjectBasicProcessIdList, &ids, sizeof(ids),
                                       nullptr) && GetLastError() != ERROR_MORE_DATA)
            Failure("check its process group", GetLastError());
        for (DWORD i = 0; i < ids.list.NumberOfProcessIdsInList; ++i) {
            const HANDLE member = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION,
                                              FALSE, DWORD(ids.list.ProcessIdList[i]));
            if (!member) continue; // already gone
            members.emplace_back(member);
            BOOL ours = FALSE; // its PID can have gone to another process meanwhile
            if (!IsProcessInJob(member, job.h, &ours) || !ours) members.pop_back();
        }
    }

    bool Over(DWORD timeout, const std::list<Handle>& members) const {
        const ULONGLONG end = GetTickCount64() + timeout;
        if (!Exited(timeout) || !EmptyJob()) return false;
        for (const auto& member : members) {
            const ULONGLONG now = GetTickCount64();
            if (WaitForSingleObject(member.h, now < end ? DWORD(end - now) : 0) != WAIT_OBJECT_0)
                return false;
        }
        return true;
    }

public:
    explicit Child(const LaunchPlan &p, bool isolate_tree = true) {
        if (isolate_tree) {
            job.h = CreateJobObjectW(nullptr, nullptr);
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
            limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            if (!job.h || !SetInformationJobObject(job.h, JobObjectExtendedLimitInformation, &limits,
                                                   sizeof(limits)))
                throw std::runtime_error("Cannot create isolated benchmark process group.");
        }
        STARTUPINFOW startup{sizeof(startup)};
        PROCESS_INFORMATION info{};
        auto command = p.command;
        if (!CreateProcessW(p.executable.c_str(), command.data(), nullptr, nullptr, FALSE,
                            CREATE_SUSPENDED | CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT,
                            p.environment.empty() ? nullptr : (void *)p.environment.data(),
                            p.directory.c_str(), &startup, &info))
            throw std::runtime_error("Cannot launch benchmark runtime.");
        process.h = info.hProcess;
        pid = info.dwProcessId;
        Handle thread(info.hThread);
        if (job.h && !AssignProcessToJobObject(job.h, process.h)) {
            TerminateProcess(process.h, 1);
            throw std::runtime_error("Cannot isolate benchmark process; it was stopped.");
        }
        if (ResumeThread(thread.h) == DWORD(-1)) {
            TerminateProcess(process.h, 1);
            throw std::runtime_error("Cannot resume benchmark runtime; it was stopped.");
        }
    }
    ~Child() {
        // Real OpenXR can start SteamVR services; own only the probe itself.
        if (!job.h && process.h && WaitForSingleObject(process.h, 0) != WAIT_OBJECT_0) {
            TerminateProcess(process.h, 1);
            WaitForSingleObject(process.h, 1000);
        }
    }
    HANDLE Process() const { return process.h; }
    DWORD Id() const { return pid; }
    bool Finished() const { return Exited(0); }

    void Stop() const {
        if (!job.h)
            throw std::logic_error("A headset probe is not a benchmark run.");
        std::list<Handle> members;
        Hold(members);
        if (!Finished()) {
            EnumWindows([](HWND window, LPARAM data) -> BOOL {
                const auto& child = *reinterpret_cast<const Child*>(data);
                DWORD owner{};
                if (GetWindowThreadProcessId(window, &owner) && owner == child.pid &&
                    WaitForSingleObject(child.process.h, 0) == WAIT_TIMEOUT)
                    PostMessageW(window, WM_CLOSE, 0, 0);
                return TRUE;
            }, reinterpret_cast<LPARAM>(this));
        }
        // A relaunch or helper can outlive the original process. Closing the
        // job also kills those children, but doesn't wait for them to exit.
        if (Over(5000, members)) return;
        Hold(members); // those started since
        const bool stopped = TerminateJobObject(job.h, 1) != FALSE;
        const DWORD error = stopped ? ERROR_SUCCESS : GetLastError();
        if (Over(stopped ? 5000 : 0, members)) return;
        // Shutdown can finish concurrently with the request, even if the
        // request failed: two more seconds. A game that is being stopped can
        // take longer to let go of its memory on a busy PC: up to 30 seconds in
        // all, rather than losing the rest of the scan.
        for (int retry = 0; retry < (stopped ? 500 : 40); ++retry) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            if (Over(0, members)) return;
        }
        if (!stopped) Failure("stop its process group", error);
        throw std::runtime_error("Perf Scan stopped because its previous benchmark (PID " +
            std::to_string(pid) + ") or a helper is still shutting down. Wait and try again.");
    }
};

// `pid` stays set until this run is seen to be over. A run that fails while the
// game is up still tries that on the way out, so its copied save and cache are
// kept only when the shutdown really could not be confirmed.
class Shutdown {
    const Child& child;
    DWORD& pid;
    bool tried{};

public:
    Shutdown(const Child& run, DWORD& unconfirmed) : child(run), pid(unconfirmed) {
        pid = child.Id();
    }
    ~Shutdown() {
        if (tried) return;
        try {
            Stop();
        } catch (...) { /* pid stays: the files are kept. */ }
    }
    Shutdown(const Shutdown&) = delete;
    Shutdown& operator=(const Shutdown&) = delete;

    void Stop() {
        tried = true;
        child.Stop();
        pid = 0;
    }
};

// A name match can be a transient process snapshot or another person's
// running game. Never exempt a PID, even if a previous run had the same one.
template <typename Find, typename Pause>
bool Ready(const std::atomic_bool& cancel, Find find, Pause pause) {
    for (unsigned attempt = 0; !cancel; ++attempt) {
        const DWORD pid = find();
        if (cancel) return false;
        if (!pid) return true;
        if (attempt == 20)
            throw std::runtime_error("Perf Scan stopped because shadps4.exe (PID " +
                std::to_string(pid) + ") is running. Check Task Manager > Details, "
                "close the game normally if needed, then retry the scan.");
        pause(std::chrono::milliseconds(100));
    }
    return false;
}
} // namespace Launcher::Benchmark::ScanProcess
