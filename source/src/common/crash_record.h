// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.
#pragma once

#ifdef _WIN64
#include <source_location>
#endif
#include <cstddef>
#include <cstdint>
#include <string>

// A crash's note in user/log/crash.txt, written in every build (the play build has no log):
// a failed check's source file and line, or an exception's code, module+offset, instruction
// bytes and remaining memory. Lines that begin with two spaces belong to the note above.
namespace Common::CrashRecord {

#ifdef _WIN32
// Publish once at eboot load. The fatal handler cannot take the guest loader's locks.
void SetGameImage(std::uintptr_t base, std::size_t size) noexcept;

// Up to 15 bytes at the instruction pointer, space-separated hex with a trailing NUL.
// The debug log and the always-on crash record must never dereference a bad PC.
struct InstructionText {
    static constexpr std::size_t MaxBytes = 15; // longest x86-64 instruction
    char text[3 * MaxBytes]{};
};
InstructionText InstructionAt(const void* pc) noexcept;
#endif

// A failed ASSERT / UNREACHABLE at `file`:`line` (the file's name only is written).
void NoteFailedCheck(const char* file, int line, bool unreachable);
#ifdef _WIN64
// Capture the error at the failing Win32 call. Keep the first coalesced wake in
// memory as context for a later crash.
void NoteSemaphoreRelease(unsigned long error, std::source_location caller, bool recovered);
#endif
// A plain line of explanation for the crash about to follow (out of memory, for one).
void Note(const char* what);
// A fatal exception's note (`exception`: an EXCEPTION_POINTERS*), written the sure way: with no
// memory taken and no lock waited on, so it is there when the process has none left (Windows;
// elsewhere nothing). For whoever knows first that a fault ends the process: the vectored
// handler in core/signals.cpp, before its log lines and shutdown, which take memory, where
// another program has put its own filter over InstallExceptionNote's, and on the game's own
// stacks, where Windows never comes to any filter. One fault is noted once, whoever brings it.
void NoteFatalException(void* exception);
// This thread is writing that note: a fault in there is the note's own to catch, and handlers
// before it pass it on.
bool NotingFatal() noexcept;
// The program ending itself, with `what` it said (std::terminate), the sure way too.
void NoteEnd(const char* what);
// Windows: an unhandled exception filter that notes the exception, then lets it end the process
// as before (the exit code is unchanged), and what the sure note needs (a handle of the log
// folder, a reserve of memory). Call once at start. With dumps on (DumpsEnabled) it also writes
// a minidump of the process: every thread's stack.
void InstallExceptionNote();

// Minidumps (Windows, dbghelp): in logs-on builds, or with VR_CRASH_DUMP=1 in any build
// (VR_CRASH_DUMP=0: never). Their symbols are the exact build's PDB, kept by whoever built it.
bool DumpsEnabled();
// A minidump of this process into user/log/<tag>-<time>.dmp (`exception`: an
// EXCEPTION_POINTERS*, or null for a live process); its file name, or empty when none was
// written. At most a few per log folder.
std::string WriteDump(const char* tag, void* exception = nullptr);

} // namespace Common::CrashRecord
