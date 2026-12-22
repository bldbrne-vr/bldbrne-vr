// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <filesystem>
#include <string_view>
#include <system_error>

// Saves that live through a PC crash (2026-12-22). For each save Bloodborne deletes backup0000,
// renames userdata0000 to backup0000 and writes a new userdata0000 (0010, the list of characters,
// the same way), about every 3 s in play. A file cut short or missing is no harm: its size and
// checksum are wrong, and the game loads the backup. A file full of zeros is: that is what an
// unused slot looks like, so the game shows no such character and starts a new one. Windows can
// leave just that when the whole PC stops (a power cut, a blue screen) before a new file's bytes
// are on the disk. Until then the rename was a copy and a delete, so after every save both the
// save and its backup were such new files. Now the backup is the old file itself, moved, and a
// save's bytes are on the disk before its close returns (1-3 ms, on the game's save thread).
namespace Core::FileSys {

// Every save mount of the guest: /savedata0 to /savedata15.
inline bool IsSavePath(std::string_view guest_path) {
    return guest_path.starts_with("/savedata");
}

// Moves the file itself (its bytes stay where they are on the disk), over an existing one. False:
// not moved, nothing changed (something holds one of the two open): the caller copies.
inline bool MoveFileOver(const std::filesystem::path& from, const std::filesystem::path& to) {
    std::error_code ec;
    std::filesystem::rename(from, to, ec);
    return !ec;
}

// Write and flush a sibling before replacing the last good param.sfo. The writer
// closes its handle before the rename (required on Windows). Never fall back to copying.
template <typename Writer>
bool ReplaceSaveMetadata(const std::filesystem::path& path, Writer write) {
    auto temp = path;
    temp += ".bbvr-tmp";
    if (write(temp) && MoveFileOver(temp, path)) {
        return true;
    }
    std::error_code ec;
    if (std::filesystem::is_regular_file(temp, ec)) {
        std::filesystem::remove(temp, ec);
    }
    return false;
}

} // namespace Core::FileSys
