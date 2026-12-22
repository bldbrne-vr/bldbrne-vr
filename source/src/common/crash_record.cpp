// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <new>
#include <string>
#include <fmt/format.h>
#include "common/crash_record.h"
#include "common/types.h"
#include "common/logging/log.h"
#include "common/path_util.h"
#include "common/thread.h"

#ifdef _WIN32
#include <windows.h>
#include <dbghelp.h>
#include <psapi.h>
#endif

namespace Common::CrashRecord {
namespace {

// A crashing process may fault on several threads at once: the first few notes are enough.
std::atomic<int> g_notes{0};
constexpr int MaxNotes = 4;

#ifdef _WIN64
// Special APCs may interrupt an allocator or the logger. Remember the first recovery
// without either one. Only the winning thread writes these fields, then publishes ready.
std::atomic_flag signal_wake_claimed{};
std::atomic_bool signal_wake_ready{};
std::source_location signal_wake_caller;
DWORD signal_wake_tid{};
#endif

const char* BaseName(const char* path) {
    const char* name = path;
    for (const char* p = path; p && *p; ++p) {
        if (*p == '/' || *p == '\\') {
            name = p + 1;
        }
    }
    return name;
}

void WriteLine(const std::string& what) {
    const std::time_t now = std::time(nullptr);
    std::tm local{};
#ifdef _WIN32
    localtime_s(&local, &now);
#else
    localtime_r(&now, &local);
#endif
    char stamp[32]{};
    std::strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M:%S", &local);
    std::string line = fmt::format("{} [{}] {}\n", stamp, Common::GetCurrentThreadName(), what);
    try {
        const auto dir = Common::FS::GetUserPath(Common::FS::PathType::LogDir);
        std::error_code ignored;
        std::filesystem::create_directories(dir, ignored);
#ifdef _WIN32
        FILE* file = _wfopen((dir / "crash.txt").c_str(), L"ab");
#else
        FILE* file = std::fopen((dir / "crash.txt").c_str(), "ab");
#endif
        if (file) {
            std::fwrite(line.data(), 1, line.size(), file);
            std::fclose(file);
        }
    } catch (...) {
        // Nothing more can be done while crashing.
    }
}

#ifdef _WIN64
void FlushRecoveredSignalWake() {
    if (!signal_wake_ready.exchange(false, std::memory_order_acquire)) {
        return;
    }
    try {
        const auto& site = signal_wake_caller;
        WriteLine(fmt::format("Recovered full signal wake earlier: ReleaseSemaphore Win32 error {} "
                              "(0x{:x}), caller {} ({}:{}), thread ID {}", ERROR_TOO_MANY_POSTS,
                              ERROR_TOO_MANY_POSTS, site.function_name(), BaseName(site.file_name()),
                              site.line(), signal_wake_tid));
    } catch (...) {
        // Optional history must not interrupt the actual fatal record.
    }
}
#endif

bool Append(const std::string& what) {
    if (g_notes.fetch_add(1) < MaxNotes) {
        WriteLine(what);
        return true;
    }
    return false;
}

#ifdef _WIN32
// ---- The sure note ------------------------------------------------------------------------
// The first note of a fatal fault takes no memory and waits on no lock: its text is put together
// by hand in a fixed buffer, crash.txt is opened with NtCreateFile below a handle of the log
// folder taken at start (CreateFileW first turns its path into an NT path on the heap), and a
// reserve of memory taken at start goes back to Windows before anything else is tried.
// 2026-12-06: a test crash with every byte the process could get already taken left no
// crash.txt, no dump and no last log line, because the formatted notes of this file need the
// heap. The note also says how much memory was left: a fault at such a moment is most often an
// allocation that came back empty and that nobody checked.
constexpr SIZE_T ReserveBytes = SIZE_T{8} << 20;
std::atomic<void*> g_reserve{nullptr};
HANDLE g_log_dir = INVALID_HANDLE_VALUE;
std::atomic<HANDLE> g_sure_file{INVALID_HANDLE_VALUE};

struct NtString {
    USHORT length;
    USHORT maximum;
    PWSTR buffer;
};
struct NtAttributes {
    ULONG length;
    HANDLE root;
    NtString* name;
    ULONG attributes;
    PVOID security;
    PVOID quality;
};
struct NtIoStatus {
    union {
        LONG status;
        PVOID pointer;
    };
    ULONG_PTR information;
};
using NtCreateFileFn = LONG(NTAPI*)(PHANDLE, ACCESS_MASK, NtAttributes*, NtIoStatus*,
                                    PLARGE_INTEGER, ULONG, ULONG, ULONG, ULONG, PVOID, ULONG);
NtCreateFileFn g_nt_create = nullptr;

void GiveBackReserve() {
    if (void* reserve = g_reserve.exchange(nullptr)) {
        VirtualFree(reserve, 0, MEM_RELEASE);
    }
}

// crash.txt by its path: this way takes memory. For a process that prepared no folder handle
// (InstallExceptionNote was not called), or where NtCreateFile refused.
HANDLE OpenByPath() {
    try {
        const auto dir = Common::FS::GetUserPath(Common::FS::PathType::LogDir);
        std::error_code ignored;
        std::filesystem::create_directories(dir, ignored);
        return CreateFileW((dir / "crash.txt").c_str(), FILE_APPEND_DATA,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    } catch (...) {
        return INVALID_HANDLE_VALUE;
    }
}

// crash.txt, open for appending; it stays open once it is (a process writes few of these notes).
HANDLE SureFile() {
    HANDLE file = g_sure_file.load();
    if (file != INVALID_HANDLE_VALUE) {
        return file;
    }
    if (g_nt_create != nullptr && g_log_dir != INVALID_HANDLE_VALUE) {
        static wchar_t text[] = L"crash.txt";
        NtString name{sizeof(text) - sizeof(wchar_t), sizeof(text), text};
        NtAttributes attributes{sizeof(NtAttributes), g_log_dir, &name,
                                0x40 /* OBJ_CASE_INSENSITIVE */, nullptr, nullptr};
        NtIoStatus status{};
        HANDLE opened = nullptr;
        // FILE_OPEN_IF; FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE.
        if (g_nt_create(&opened, FILE_APPEND_DATA | SYNCHRONIZE, &attributes, &status, nullptr,
                        FILE_ATTRIBUTE_NORMAL,
                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, 3, 0x20 | 0x40,
                        nullptr, 0) >= 0) {
            file = opened;
        }
    }
    if (file == INVALID_HANDLE_VALUE) {
        file = OpenByPath();
    }
    if (file != INVALID_HANDLE_VALUE) {
        g_sure_file.store(file);
    }
    return file;
}

// Text in a fixed buffer; what does not fit is dropped.
struct Text {
    char* at;
    char* end;
    void Put(char c) {
        if (at < end) {
            *at++ = c;
        }
    }
    void Str(const char* s) {
        for (; s != nullptr && *s != '\0'; ++s) {
            Put(*s);
        }
    }
    void Dec(u64 v, int width = 0) {
        char digits[20];
        int n = 0;
        do {
            digits[n++] = static_cast<char>('0' + v % 10);
            v /= 10;
        } while (v != 0);
        for (int i = n; i < width; ++i) {
            Put('0');
        }
        while (n > 0) {
            Put(digits[--n]);
        }
    }
    void Hex(u64 v, int width = 0) {
        char digits[16];
        int n = 0;
        do {
            digits[n++] = "0123456789abcdef"[v & 15];
            v >>= 4;
        } while (v != 0);
        Str("0x");
        for (int i = n; i < width; ++i) {
            Put('0');
        }
        while (n > 0) {
            Put(digits[--n]);
        }
    }
};

void SureWrite(const char* begin, const Text& text) {
    const HANDLE file = SureFile();
    if (file == INVALID_HANDLE_VALUE || text.at <= begin) {
        return;
    }
    DWORD written = 0;
    WriteFile(file, begin, static_cast<DWORD>(text.at - begin), &written, nullptr);
    FlushFileBuffers(file);
}

// "2026-12-06 14:03:11 [thread 1234] ": the thread's name follows on a line of its own, since
// asking for it takes memory.
void Stamp(Text& t) {
    SYSTEMTIME now{};
    GetLocalTime(&now);
    t.Dec(now.wYear, 4);
    t.Put('-');
    t.Dec(now.wMonth, 2);
    t.Put('-');
    t.Dec(now.wDay, 2);
    t.Put(' ');
    t.Dec(now.wHour, 2);
    t.Put(':');
    t.Dec(now.wMinute, 2);
    t.Put(':');
    t.Dec(now.wSecond, 2);
    t.Str(" [thread ");
    t.Dec(GetCurrentThreadId());
    t.Str("] ");
}

// Windows' figures, in MiB. `more`: what this process could still be given (RAM and page file
// together, or less under a limit set on the process); `limit`: all Windows can give in all.
struct Memory {
    bool have_own{};
    bool have_all{};
    u64 own{}, own_peak{};
    u64 more{}, limit{}, ram_free{}, ram{};
};
Memory ReadMemory() {
    Memory m;
    PROCESS_MEMORY_COUNTERS_EX own{};
    own.cb = sizeof(own);
    if (K32GetProcessMemoryInfo(GetCurrentProcess(),
                                reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&own), sizeof(own))) {
        m.have_own = true;
        m.own = own.PrivateUsage >> 20;
        m.own_peak = own.PeakPagefileUsage >> 20;
    }
    MEMORYSTATUSEX all{};
    all.dwLength = sizeof(all);
    if (GlobalMemoryStatusEx(&all)) {
        m.have_all = true;
        m.more = all.ullAvailPageFile >> 20;
        m.limit = all.ullTotalPageFile >> 20;
        m.ram_free = all.ullAvailPhys >> 20;
        m.ram = all.ullTotalPhys >> 20;
    }
    // A limit set on this process alone (its job's) is not in those figures, and may be nearer.
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION job{};
    if (m.have_own && m.have_all &&
        QueryInformationJobObject(nullptr, JobObjectExtendedLimitInformation, &job, sizeof(job),
                                  nullptr) &&
        (job.BasicLimitInformation.LimitFlags & JOB_OBJECT_LIMIT_PROCESS_MEMORY) != 0) {
        const u64 limit = job.ProcessMemoryLimit >> 20;
        const u64 left = limit > m.own ? limit - m.own : 0;
        if (left < m.more) {
            m.more = left;
            m.limit = limit;
        }
    }
    return m;
}
// With less than this left to give, a crash is put down to memory: the launcher reads "out of
// memory" in this file and tells the player what helps (launcher/core.cpp RecentCrashRecord).
constexpr u64 AlmostNoneMiB = 256;
// Once per process: a failed check and the exception that ends it are one crash.
std::atomic<bool> g_memory_noted{false};
void MemoryLines(Text& t, const Memory& m) {
    if ((!m.have_own && !m.have_all) || g_memory_noted.exchange(true)) {
        return;
    }
    t.Str("  memory:");
    if (m.have_own) {
        t.Str(" the game held ");
        t.Dec(m.own);
        t.Str(" MiB (at most ");
        t.Dec(m.own_peak);
        t.Str(");");
    }
    if (m.have_all) {
        t.Str(" Windows could give it ");
        t.Dec(m.more);
        t.Str(" MiB more (limit ");
        t.Dec(m.limit);
        t.Str(" MiB); RAM ");
        t.Dec(m.ram_free);
        t.Str(" MiB free of ");
        t.Dec(m.ram);
    }
    t.Put('\n');
    if (m.have_all && m.more < AlmostNoneMiB) {
        t.Str("  out of memory: Windows had almost nothing more to give the game\n");
    }
}

// One sure note at a time, in one buffer. A thread that finds it taken waits a little, then
// goes without (the other thread's fault is the first one).
std::atomic_flag g_sure_busy{};
std::atomic<DWORD> g_sure_thread{0};
char g_sure_text[1536];
wchar_t g_sure_wide[MAX_PATH];
bool SureEnter() {
    for (int tries = 0; g_sure_busy.test_and_set(std::memory_order_acquire); ++tries) {
        if (tries >= 200) {
            return false;
        }
        Sleep(1);
    }
    g_sure_thread.store(GetCurrentThreadId(), std::memory_order_relaxed);
    return true;
}
void SureLeave() {
    g_sure_thread.store(0, std::memory_order_relaxed);
    g_sure_busy.clear(std::memory_order_release);
}

// Single writer at game load. An odd or changed version means that the fault
// interrupted publication. Omit the mapping in that case, never spin or wait.
static_assert(std::atomic<uintptr_t>::is_always_lock_free);
static_assert(std::atomic<size_t>::is_always_lock_free);
constinit std::atomic<uintptr_t> g_game_version{};
constinit std::atomic<uintptr_t> g_game_base{};
constinit std::atomic<size_t> g_game_size{};

bool GameImageLines(Text& t, uintptr_t pc) {
    const uintptr_t version = g_game_version.load();
    const uintptr_t base = g_game_base.load();
    const size_t size = g_game_size.load();
    if (!base || !size || (version & 1) || version != g_game_version.load()) {
        return false;
    }
    t.Str("  game: eboot.bin base ");
    t.Hex(base);
    t.Str(" size ");
    t.Hex(size);
    t.Put('\n');
    if (pc < base || pc - base >= size) {
        return false;
    }
    t.Str("  in eboot.bin+");
    t.Hex(pc - base);
    t.Put('\n');
    return true;
}

// "name.dll+0x1234" of the module `address` is in; false outside every module.
bool ModuleText(Text& t, const void* address) {
    HMODULE module{};
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            static_cast<LPCWSTR>(address), &module) ||
        GetModuleFileNameW(module, g_sure_wide, MAX_PATH) == 0) {
        return false;
    }
    g_sure_wide[MAX_PATH - 1] = L'\0';
    const wchar_t* name = g_sure_wide;
    for (const wchar_t* p = g_sure_wide; *p != L'\0'; ++p) {
        if (*p == L'\\' || *p == L'/') {
            name = p + 1;
        }
    }
    for (; *name != L'\0'; ++name) {
        t.Put(*name >= 0x20 && *name < 0x7f ? static_cast<char>(*name) : '?');
    }
    t.Put('+');
    t.Hex(reinterpret_cast<uintptr_t>(address) - reinterpret_cast<uintptr_t>(module));
    return true;
}
// A C++ exception (0xE06D7363, the Microsoft ABI): "  a C++ exception of type <name>", the
// name as the compiler writes it (".?AVbad_alloc@std@@" is std::bad_alloc). Its parameters: a
// magic number, the thrown object, its ThrowInfo and the module base the ThrowInfo's offsets
// count from; ThrowInfo's fourth field leads to the catchable types (a count, then offsets),
// a catchable type's second field to its type descriptor, whose name follows two pointers.
void CxxTypeLine(Text& t, const EXCEPTION_RECORD* r) {
    if (r->ExceptionCode != 0xE06D7363 || r->NumberParameters < 4 ||
        r->ExceptionInformation[2] == 0) {
        return;
    }
    const auto base = static_cast<uintptr_t>(r->ExceptionInformation[3]);
    const auto* info = reinterpret_cast<const s32*>(r->ExceptionInformation[2]);
    const auto* types = reinterpret_cast<const s32*>(base + static_cast<u32>(info[3]));
    if (info[3] == 0 || types[0] <= 0) {
        return;
    }
    const auto* type = reinterpret_cast<const s32*>(base + static_cast<u32>(types[1]));
    const char* name =
        reinterpret_cast<const char*>(base + static_cast<u32>(type[1])) + 2 * sizeof(void*);
    t.Str("  a C++ exception of type ");
    for (int i = 0; i < 96 && name[i] != '\0'; ++i) {
        t.Put(name[i] >= 0x20 && name[i] < 0x7f ? name[i] : '?');
    }
    t.Put('\n');
}

void ThreadNameLine(Text& t) {
    try {
        const std::string name = Common::GetCurrentThreadName();
        if (!name.empty()) {
            t.Str("  thread name: ");
            t.Str(name.c_str());
            t.Put('\n');
        }
    } catch (...) {
        // no memory for the name: the thread's number is in the note
    }
}

LONG WINAPI NoteException(EXCEPTION_POINTERS* info);

// The fault noted last: the vectored handler (core/signals.cpp) and the unhandled-exception
// filter both come here with the same one.
DWORD g_sure_code{};
uintptr_t g_sure_address{};
DWORD g_sure_fault_thread{};
int g_sure_notes{};

void SureFatalBody(const EXCEPTION_POINTERS* info) {
    const EXCEPTION_RECORD* r = info->ExceptionRecord;
    const auto address = reinterpret_cast<uintptr_t>(r->ExceptionAddress);
    if ((r->ExceptionCode == g_sure_code && address == g_sure_address &&
         GetCurrentThreadId() == g_sure_fault_thread) ||
        g_sure_notes >= MaxNotes) {
        return;
    }
    g_sure_code = r->ExceptionCode;
    g_sure_address = address;
    g_sure_fault_thread = GetCurrentThreadId();
    ++g_sure_notes;

    // 1. What matters, with nothing that can fail for want of memory or wait on a lock.
    Text t{g_sure_text, g_sure_text + sizeof(g_sure_text)};
    Stamp(t);
    t.Str("exception ");
    t.Hex(r->ExceptionCode, 8);
    t.Str(" at ");
    t.Hex(address);
    if ((r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION ||
         r->ExceptionCode == EXCEPTION_IN_PAGE_ERROR) &&
        r->NumberParameters >= 2) {
        const auto kind = r->ExceptionInformation[0];
        t.Str(kind == 0 ? ", reading " : kind == 1 ? ", writing " : ", executing ");
        t.Hex(r->ExceptionInformation[1]);
        if (r->ExceptionCode == EXCEPTION_IN_PAGE_ERROR && r->NumberParameters >= 3) {
            t.Str(", status "); // why Windows could not bring the page in
            t.Hex(r->ExceptionInformation[2], 8);
        }
    }
    t.Put('\n');
    MemoryLines(t, ReadMemory());
    const bool in_game = GameImageLines(t, address);
    SureWrite(g_sure_text, t);
    GiveBackReserve();

    // 2. Sample the faulting instruction, never the address it tried to read or write.
    // Keep this before module lookup, which can stall if the loader was interrupted.
    t.at = g_sure_text;
    t.Str("  instruction bytes: ");
    t.Str(InstructionAt(r->ExceptionAddress).text);
    t.Put('\n');
    SureWrite(g_sure_text, t);

    // 3. The rest asks the loader and the heap; the lines above are already in the file.
    t.at = g_sure_text;
    if (!in_game) {
        t.Str("  in ");
        if (!ModuleText(t, r->ExceptionAddress)) {
            t.Str("no module: guest code or generated code");
        }
        t.Put('\n');
    }
    CxxTypeLine(t, r);
    ThreadNameLine(t);
    // Another program's filter in place of this file's: its note would not have been written.
    const auto filter = SetUnhandledExceptionFilter(NoteException);
    if (filter != NoteException) {
        SetUnhandledExceptionFilter(filter); // theirs stays, as it was
        t.Str("  the crash handler had been replaced by ");
        if (filter == nullptr) {
            t.Str("none");
        } else if (!ModuleText(t, reinterpret_cast<const void*>(filter))) {
            t.Hex(reinterpret_cast<uintptr_t>(filter));
        }
        t.Put('\n');
    }
    SureWrite(g_sure_text, t);
}

// A fault inside the note itself ends the note, not the process's last words (NotingFatal:
// the vectored handler passes such a fault on to the __except here). On one of the game's own
// stacks Windows reaches no __except either: the process ends there, the note's first part
// written.
void SureFatal(const EXCEPTION_POINTERS* info) {
    if (!SureEnter()) {
        return;
    }
    __try {
        SureFatalBody(info);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        // what was written, was written
    }
    SureLeave();
}

// The memory lines alone, under a note the formatted way has just written.
void SureMemory(const Memory& memory) {
    if (!SureEnter()) {
        return;
    }
    Text t{g_sure_text, g_sure_text + sizeof(g_sure_text)};
    MemoryLines(t, memory);
    SureWrite(g_sure_text, t);
    SureLeave();
}

// A failed check's note, where there was no memory to format it.
void SureCheck(const char* what, const char* file, int line, const Memory& memory) {
    if (!SureEnter()) {
        return;
    }
    Text t{g_sure_text, g_sure_text + sizeof(g_sure_text)};
    Stamp(t);
    t.Str(what);
    t.Str(" at ");
    t.Str(file);
    t.Put(':');
    t.Dec(static_cast<u64>(line < 0 ? 0 : line));
    t.Put('\n');
    MemoryLines(t, memory);
    SureWrite(g_sure_text, t);
    SureLeave();
}

// operator new found no memory (std::set_new_handler): the note, once, then the std::bad_alloc
// that would have been thrown without this. 2026-12-06: with all its memory taken the game
// ended with exit code 0xe06d7363 (an uncaught C++ exception) and nothing written. Game threads
// run on the game's own stacks (pthread.cpp _runOnAnotherStack), which Windows does not walk
// back to the unhandled-exception filter: an exception nobody catches there ends the process
// with no note at all, so the note is written here, where the memory is found missing.
void NoMemoryForNew() {
    static std::atomic<bool> noted{false};
    if (!noted.exchange(true)) {
        void* callers[12]{};
        const USHORT count = RtlCaptureStackBackTrace(1, 12, callers, nullptr);
        const Memory memory = ReadMemory();
        if (SureEnter()) {
            Text t{g_sure_text, g_sure_text + sizeof(g_sure_text)};
            Stamp(t);
            t.Str("out of memory: an allocation failed (operator new)\n");
            MemoryLines(t, memory);
            // Its callers, where Windows can walk the stack: not on one of the game's own.
            if (count > 0) {
                t.Str("  asked for by");
                for (USHORT i = 0; i < count; ++i) {
                    t.Put(' ');
                    t.Hex(reinterpret_cast<uintptr_t>(callers[i]));
                }
                t.Put('\n');
            } else {
                t.Str("  asked for on one of the game's own stacks (a game thread)\n");
            }
            SureWrite(g_sure_text, t);
            SureLeave();
        }
    }
    throw std::bad_alloc{};
}

// The program ending itself (std::terminate: an exception nobody caught, std::bad_alloc first
// among them).
void SureEnd(const char* what) {
    const Memory memory = ReadMemory();
    if (!SureEnter()) {
        return;
    }
    Text t{g_sure_text, g_sure_text + sizeof(g_sure_text)};
    Stamp(t);
    t.Str("the program ended itself: ");
    t.Str(what != nullptr ? what : "no reason given");
    t.Put('\n');
    MemoryLines(t, memory);
    SureWrite(g_sure_text, t);
    SureLeave();
    GiveBackReserve();
}
#endif

#ifdef _WIN32
LONG WINAPI NoteException(EXCEPTION_POINTERS* info) {
    const EXCEPTION_RECORD* r = info ? info->ExceptionRecord : nullptr;
    if (r) {
        // The sure note first (nothing, where the vectored handler already wrote this fault's):
        // all that follows takes memory.
        SureFatal(info);
#ifdef _WIN64
        FlushRecoveredSignalWake();
#endif
        Common::Log::Flush();
        static std::atomic<bool> dumped{false};
        if (DumpsEnabled() && !dumped.exchange(true)) {
            try {
                const std::string dump = WriteDump("crash", info);
                if (!dump.empty()) {
                    Append(fmt::format("a dump of every thread: {}", dump));
                }
            } catch (...) {
                // No memory for the dump's line: the fault's own note is written.
            }
        }
    }
    return EXCEPTION_CONTINUE_SEARCH; // the process ends as it would have, with the same code
}
#endif

} // namespace

#ifdef _WIN32
void SetGameImage(std::uintptr_t base, std::size_t size) noexcept {
    ++g_game_version;
    g_game_base.store(base);
    g_game_size.store(size);
    ++g_game_version;
}

InstructionText InstructionAt(const void* pc) noexcept {
    constexpr InstructionText unavailable{"unavailable"};
    MEMORY_BASIC_INFORMATION region{};
    constexpr DWORD readable_code =
        PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    if (!pc || VirtualQuery(pc, &region, sizeof(region)) != sizeof(region) ||
        region.State != MEM_COMMIT || (region.Protect & PAGE_GUARD) ||
        !(region.Protect & readable_code)) {
        return unavailable;
    }

    // Stop at a protection boundary, even if only a prefix of the instruction fits.
    // The mapping may change after VirtualQuery. Let Windows do the actual copy.
    const auto offset = reinterpret_cast<uintptr_t>(pc) -
                        reinterpret_cast<uintptr_t>(region.BaseAddress);
    if (offset >= region.RegionSize) {
        return unavailable;
    }
    u8 bytes[InstructionText::MaxBytes];
    const SIZE_T remaining = region.RegionSize - offset;
    const SIZE_T count = remaining < sizeof(bytes) ? remaining : sizeof(bytes);
    SIZE_T copied = 0;
    if (!ReadProcessMemory(GetCurrentProcess(), pc, bytes, count, &copied) || copied != count) {
        return unavailable;
    }

    InstructionText result{};
    Text t{result.text, result.text + sizeof(result.text) - 1};
    constexpr char hex[] = "0123456789abcdef";
    for (SIZE_T i = 0; i < count; ++i) {
        if (i != 0) {
            t.Put(' ');
        }
        t.Put(hex[bytes[i] >> 4]);
        t.Put(hex[bytes[i] & 15]);
    }
    return result;
}
#endif

bool DumpsEnabled() {
    static const bool on = [] {
        const char* v = std::getenv("VR_CRASH_DUMP");
        if (v != nullptr && *v != '\0') {
            return v[0] != '0';
        }
        return Common::Log::Enabled;
    }();
    return on;
}

std::string WriteDump(const char* tag, void* exception) {
#ifdef _WIN32
    try {
        const auto dir = Common::FS::GetUserPath(Common::FS::PathType::LogDir);
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        int existing = 0;
        for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
            existing += entry.path().extension() == ".dmp" ? 1 : 0;
        }
        if (existing >= 6) {
            return {}; // a few are plenty; old ones are the player's to clear
        }
        using WriteFn = BOOL(WINAPI*)(HANDLE, DWORD, HANDLE, MINIDUMP_TYPE,
                                      PMINIDUMP_EXCEPTION_INFORMATION,
                                      PMINIDUMP_USER_STREAM_INFORMATION,
                                      PMINIDUMP_CALLBACK_INFORMATION);
        static HMODULE dbghelp = LoadLibraryW(L"dbghelp.dll");
        const auto write =
            dbghelp ? reinterpret_cast<WriteFn>(GetProcAddress(dbghelp, "MiniDumpWriteDump"))
                    : nullptr;
        if (write == nullptr) {
            return {};
        }
        const std::time_t now = std::time(nullptr);
        std::tm local{};
        localtime_s(&local, &now);
        char stamp[32]{};
        std::strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &local);
        const std::string name = fmt::format("{}-{}.dmp", tag, stamp);
        const HANDLE file = CreateFileW((dir / name).c_str(), GENERIC_WRITE, 0, nullptr,
                                        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) {
            return {};
        }
        MINIDUMP_EXCEPTION_INFORMATION exception_info{};
        exception_info.ThreadId = GetCurrentThreadId();
        exception_info.ExceptionPointers = static_cast<EXCEPTION_POINTERS*>(exception);
        exception_info.ClientPointers = FALSE;
        const auto type = static_cast<MINIDUMP_TYPE>(MiniDumpWithThreadInfo |
                                                     MiniDumpWithUnloadedModules |
                                                     MiniDumpWithHandleData);
        const BOOL ok = write(GetCurrentProcess(), GetCurrentProcessId(), file, type,
                              exception ? &exception_info : nullptr, nullptr, nullptr);
        CloseHandle(file);
        return ok ? name : std::string{};
    } catch (...) {
        return {};
    }
#else
    (void)tag;
    (void)exception;
    return {};
#endif
}

void NoteFailedCheck(const char* file, int line, bool unreachable) {
    const char* what = unreachable ? "unreachable code reached" : "a check failed";
#ifdef _WIN32
    // How much memory was left, read before the reserve goes back: many a failed check is an
    // allocation that came back empty (2026-12-06: with the game's memory capped, liverpool.h's
    // "unreachable" was one, and its note did not say so).
    const Memory memory = ReadMemory();
    GiveBackReserve();
#endif
#ifdef _WIN64
    FlushRecoveredSignalWake();
#endif
    [[maybe_unused]] bool written = false;
    try {
        written = Append(fmt::format("{} at {}:{}", what, BaseName(file), line));
#ifdef _WIN32
        if (written) {
            SureMemory(memory);
        }
#endif
    } catch (...) {
#ifdef _WIN32
        SureCheck(what, BaseName(file), line, memory); // no memory for the line above
#endif
    }
    Common::Log::Flush(); // the check's message, still queued for the log file
}

#ifdef _WIN64
void NoteSemaphoreRelease(unsigned long error, std::source_location caller, bool recovered) {
    if (recovered) {
        if (!signal_wake_claimed.test(std::memory_order_relaxed) &&
            !signal_wake_claimed.test_and_set(std::memory_order_relaxed)) {
            signal_wake_caller = caller;
            signal_wake_tid = GetCurrentThreadId();
            signal_wake_ready.store(true, std::memory_order_release);
        }
        return;
    }
    // Ordinary diagnostic notes may have exhausted MaxNotes before this failure.
    // Reserve a line for the first fatal semaphore error and its exact caller.
    static std::atomic_flag fatal_wake_recorded{};
    if (fatal_wake_recorded.test_and_set(std::memory_order_relaxed)) {
        return;
    }
    FlushRecoveredSignalWake();
    const auto line = fmt::format("Fatal semaphore release: ReleaseSemaphore Win32 error {} "
                                  "(0x{:x}), caller {} ({}:{})", error, error,
                                  caller.function_name(), BaseName(caller.file_name()),
                                  caller.line());
    WriteLine(line);
    LOG_CRITICAL(Debug, "{}", line);
    Common::Log::Flush();
}
#endif

void Note(const char* what) {
    Append(what);
}

void NoteFatalException(void* exception) {
#ifdef _WIN32
    const auto* info = static_cast<const EXCEPTION_POINTERS*>(exception);
    if (info != nullptr && info->ExceptionRecord != nullptr) {
        SureFatal(info);
    }
#else
    (void)exception;
#endif
}

bool NotingFatal() noexcept {
#ifdef _WIN32
    return g_sure_thread.load(std::memory_order_relaxed) == GetCurrentThreadId();
#else
    return false;
#endif
}

void NoteEnd(const char* what) {
#ifdef _WIN32
    SureEnd(what);
#else
    Append(fmt::format("the program ended itself: {}", what ? what : ""));
#endif
}

void InstallExceptionNote() {
#ifdef _WIN32
    SetUnhandledExceptionFilter(NoteException);
    // What the sure note needs, taken while there is memory to be had: the log folder's handle
    // (crash.txt is opened below it, and only when there is a crash to write), NtCreateFile,
    // and the reserve the first fatal note gives back to Windows.
    try {
        const auto dir = Common::FS::GetUserPath(Common::FS::PathType::LogDir);
        std::error_code ignored;
        std::filesystem::create_directories(dir, ignored);
        g_log_dir = CreateFileW(dir.c_str(), FILE_LIST_DIRECTORY | SYNCHRONIZE,
                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    } catch (...) {
        // The sure note then opens crash.txt by its path, as the other notes do.
    }
    if (const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll")) {
        g_nt_create = reinterpret_cast<NtCreateFileFn>(GetProcAddress(ntdll, "NtCreateFile"));
    }
    g_reserve.store(VirtualAlloc(nullptr, ReserveBytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    std::set_new_handler(NoMemoryForNew);
#endif
}

} // namespace Common::CrashRecord
