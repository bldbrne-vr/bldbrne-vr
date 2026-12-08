// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
// LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
// changes under the same licence, and release any model trained on this file as it requires.
#pragma once
#include <filesystem>
#include <optional>
#include <string>
#include <system_error>

namespace Launcher {
// The arguments after the program's own path in a Windows command line, exactly as typed: the
// path ends at its closing quote, or at the first space or tab when it is unquoted.
inline const wchar_t* ArgumentsAfterProgram(const wchar_t* line) {
    if (*line == L'"') {
        ++line;
        while (*line && *line != L'"') ++line;
        if (*line) ++line;
    } else {
        while (*line && *line != L' ' && *line != L'\t') ++line;
    }
    while (*line == L' ' || *line == L'\t') ++line;
    return line;
}

// The Bldbrne-VR.exe in the install folder's root, the one Velopack keeps across updates, is a
// copy of this launcher (package.ps1 hands the launcher to vpk as its starter). That copy starts
// nothing of its own: it runs the updater, which applies a downloaded update if one waits and then
// starts the launcher in current\, "Update.exe start -- <arguments>", as Velopack's own stub does.
//
// Why a copy and not a small starter (2026-11-29): VirusTotal flagged every small starter we
// shipped or tried (Velopack's own, and ours with and without an icon, 2 to 5 engines): a tiny
// program whose only job is to start another one is what antivirus hunts for. The launcher itself
// scanned clean.
//
// The command line to run when `exe` is that copy (Update.exe beside it and the launcher in
// current\ below it), otherwise nothing.
inline std::optional<std::wstring> InstallRootHandOver(const std::filesystem::path& exe,
                                                       const wchar_t* command_line) {
    std::error_code error;
    const auto folder = exe.parent_path();
    if (!std::filesystem::is_regular_file(folder / L"Update.exe", error) ||
        !std::filesystem::is_regular_file(folder / L"current" / exe.filename(), error))
        return std::nullopt;
    std::wstring command = L"\"" + (folder / L"Update.exe").native() + L"\" start --";
    const wchar_t* rest = ArgumentsAfterProgram(command_line);
    if (*rest) {
        command += L' ';
        command += rest;
    }
    return command;
}
} // namespace Launcher
