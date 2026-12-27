// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <format>
#include <string>
#include <utility>
#include <vector>

#include "common/io_file.h"
#include "common/scope_exit.h"
#include "core/file_format/psf.h"

namespace Libraries::SaveData::Backup {

enum class RestoreMode { Explicit, OnMount };
inline constexpr auto RestoreWork = "sce_restore";

namespace Detail {
namespace fs = std::filesystem;

// A marker means the previous mount did not close cleanly. Even a metadata-only
// flush failure leaves it. Bloodborne checks its own userdata/backup pairs, so
// never replace or mix a live set with a different generation on that evidence.
inline bool HasLiveData(const fs::path& save) {
    for (const auto& item : fs::directory_iterator(save)) {
        const auto name = item.path().filename();
        if (name != "sce_sys" && name != "sce_backup" && name != "sce_backup_old" &&
            name != "sce_backup_tmp") {
            return true;
        }
    }
    return false;
}

inline bool MatchingMetadata(const PSF& sfo, const fs::path& save) {
    const auto directory = sfo.GetString("SAVEDATA_DIRECTORY");
    const auto title = sfo.GetString("TITLE_ID");
    return (!directory || *directory == save.filename().string()) &&
           (!title || *title == save.parent_path().filename().string());
}

inline bool ValidSnapshot(const fs::path& save, const fs::path& source) {
    // Probe reserved names on disk so case aliases are rejected on Windows too.
    if (!fs::is_directory(fs::symlink_status(source)) || fs::exists(source / "corrupted") ||
        fs::exists(source / "sce_sys/corrupted") || fs::exists(source / "sce_backup") ||
        fs::exists(source / "sce_backup_old") || fs::exists(source / "sce_backup_tmp") ||
        fs::exists(source / RestoreWork)) {
        return false;
    }
    bool payload = false;
    for (const auto& item : fs::recursive_directory_iterator(source)) {
        const auto type = item.symlink_status().type();
        if (type != fs::file_type::directory && type != fs::file_type::regular) {
            return false;
        }
        const auto rel = item.path().lexically_relative(source);
        if (*rel.begin() != "sce_sys" && type == fs::file_type::regular && item.file_size() > 0) {
            payload = true;
        }
    }
    PSF sfo;
    if (!payload || !sfo.Open(source / "sce_sys/param.sfo") || !MatchingMetadata(sfo, save)) {
        return false;
    }
    if (save.filename().string().starts_with("sce_sdmemory") &&
        (!fs::is_regular_file(source / "memory.dat") ||
         fs::file_size(source / "memory.dat") == 0)) {
        return false;
    }
    if (save.filename() == "SPRJ0005") {
        if (!sfo.GetString("SAVEDATA_DIRECTORY") || !sfo.GetString("TITLE_ID")) {
            return false;
        }
        // Require Bloodborne's fixed-size slots and index. The game's rotating
        // copies are optional, but never replace one with a short write.
        for (int i = 0; i <= 10; ++i) {
            const auto suffix = std::format("{:04}", i);
            const auto size = i == 10 ? 0x40000u : 0x140000u;
            const auto file = source / ("userdata" + suffix);
            const auto previous = source / ("backup" + suffix);
            if (!fs::is_regular_file(file) || fs::file_size(file) != size ||
                (fs::exists(previous) &&
                 (!fs::is_regular_file(previous) || fs::file_size(previous) != size))) {
                return false;
            }
        }
    }
    return true;
}

// A crash between rotating the old backup and publishing the new one leaves
// the previous generation under its old name. Never select an unfinished copy.
inline fs::path SnapshotPath(const fs::path& save) {
    const auto current = save / "sce_backup";
    std::error_code ec;
    if (!fs::exists(current, ec) && !ec && fs::exists(save / "sce_backup_old", ec)) {
        return save / "sce_backup_old";
    }
    return current;
}

// Search and mount must agree on the slot even if only the backup SFO parses.
inline bool ReadBackupMetadata(const fs::path& save, PSF& result) {
    PSF sfo;
    if (!sfo.Open(SnapshotPath(save) / "sce_sys/param.sfo") || !MatchingMetadata(sfo, save)) {
        return false;
    }
    result = std::move(sfo);
    return true;
}

// Keep the worker's shared opens. Check short transfers and the final disk flush
// before rotating either the backup or the live save. No whole-file allocation.
inline void CopyCommitted(const fs::path& from, const fs::path& to) {
    const auto type = fs::symlink_status(from).type();
    if (type == fs::file_type::directory) {
        fs::create_directory(to);
        for (const auto& entry : fs::directory_iterator(from)) {
            CopyCommitted(entry.path(), to / entry.path().filename());
        }
        return;
    }
    const auto io_error = std::make_error_code(std::errc::io_error);
    if (type != fs::file_type::regular) {
        throw fs::filesystem_error("Unexpected save entry", from, io_error);
    }
    using namespace Common::FS;
    IOFile src{from, FileAccessMode::Read, FileType::BinaryFile, FileShareFlag::ShareReadWrite};
    if (!src.IsOpen()) {
        throw fs::filesystem_error("Cannot read save", from, io_error);
    }
    IOFile dst{to, FileAccessMode::Create, FileType::BinaryFile, FileShareFlag::ShareNone};
    if (!dst.IsOpen()) {
        throw fs::filesystem_error("Cannot create staged save", to, io_error);
    }
    const auto size = fs::file_size(from);
    auto remaining = size;
    std::vector<u8> buffer(std::min<std::uintmax_t>(remaining, 128 * 1024));
    while (remaining != 0) {
        const auto count = std::min<std::uintmax_t>(remaining, buffer.size());
        if (std::fread(buffer.data(), 1, count, src.file) != count ||
            std::fwrite(buffer.data(), 1, count, dst.file) != count) {
            throw fs::filesystem_error("Incomplete save copy", from, to, io_error);
        }
        remaining -= count;
    }
    if (std::ferror(dst.file) || !dst.Commit() || fs::file_size(from) != size ||
        fs::file_size(to) != size) {
        throw fs::filesystem_error("Failed to flush staged save", to, io_error);
    }
}

// Caller holds RunningMutex. Never rotate the last good copy out of the way
// until the new one passes the same checks that restoration will use.
inline void PublishBackup(const fs::path& save) {
    const auto current = save / "sce_backup";
    const auto previous = save / "sce_backup_old";
    const auto next = save / "sce_backup_tmp";
    if (fs::exists(save / "sce_sys/corrupted") || !ValidSnapshot(save, next)) {
        throw fs::filesystem_error("Incomplete save backup", next,
                                   std::make_error_code(std::errc::io_error));
    }
    const bool rotate = fs::exists(current);
    if (rotate) {
        fs::remove_all(previous);
        fs::rename(current, previous);
    }
    std::error_code ec;
    fs::rename(next, current, ec);
    if (ec) {
        if (rotate) {
            fs::rename(previous, current);
        }
        throw fs::filesystem_error("Failed to publish save backup", next, current, ec);
    }
    fs::remove_all(previous, ec);
}

// Caller holds RunningMutex. Nothing live is removed to make room for a copy.
// Stage first, then use same-volume renames. Leave the originals in the work
// directory if Windows prevents a rollback. Never reuse a previous work area.
inline bool RestoreFiles(const fs::path& save, RestoreMode mode) {
    const auto source = SnapshotPath(save);
    const auto work = save / RestoreWork;
    const auto next = work / "next";
    const auto old = work / "old";
    if (!fs::exists(source) || (mode == RestoreMode::OnMount && HasLiveData(save))) {
        return false;
    }
    if (!ValidSnapshot(save, source)) {
        throw fs::filesystem_error("Incomplete save backup", source,
                                   std::make_error_code(std::errc::illegal_byte_sequence));
    }
    if (!fs::create_directory(work)) {
        throw fs::filesystem_error("Pending save recovery", work,
                                   std::make_error_code(std::errc::file_exists));
    }

    struct Move {
        fs::path from, to;
    };
    std::vector<Move> moves;
    size_t completed = 0;
    SCOPE_EXIT {
        std::error_code ec;
        while (completed > 0) {
            const auto& move = moves[--completed];
            fs::rename(move.to, move.from, ec);
            if (ec) {
                return; // Keep both generations and block the next mount.
            }
        }
        fs::remove_all(work, ec);
    };

    fs::create_directory(old);
    CopyCommitted(source, next);
    if (!ValidSnapshot(save, next)) {
        throw fs::filesystem_error("Incomplete staged save", next,
                                   std::make_error_code(std::errc::io_error));
    }
    const auto plan = [&](const fs::path& name) {
        if (fs::exists(save / name)) {
            if (mode == RestoreMode::OnMount && name != "sce_sys") {
                throw fs::filesystem_error("Live save appeared during recovery", save / name,
                                           std::make_error_code(std::errc::file_exists));
            }
            moves.push_back({save / name, old / name});
        }
        moves.push_back({next / name, save / name});
    };
    for (const auto& item : fs::directory_iterator(next)) {
        if (item.path().filename() != "sce_sys") {
            plan(item.path().filename());
        }
    }
    // An explicit Bloodborne restore replaces the rotating copies as a set, too.
    // Retire absent copies through the same rollback plan as the files being replaced.
    if (mode == RestoreMode::Explicit && save.filename() == "SPRJ0005") {
        for (int i = 0; i <= 10; ++i) {
            const auto name = std::format("backup{:04}", i);
            if (!fs::exists(next / name) && fs::is_regular_file(fs::symlink_status(save / name))) {
                moves.push_back({save / name, old / name});
            }
        }
    } else if (mode == RestoreMode::Explicit) {
        // Other games have no fixed slot list. Retire every live-only payload entry
        // (including the sdmemory corruption marker) with the same rollback guarantees.
        // Compare by identity so a Windows case alias cannot move the backup.
        const auto reserved = [&](const fs::path& path) {
            for (const auto* dir : {"sce_backup", "sce_backup_old", "sce_backup_tmp", RestoreWork}) {
                if (fs::exists(save / dir) && fs::equivalent(path, save / dir)) {
                    return true;
                }
            }
            return false;
        };
        for (const auto& item : fs::directory_iterator(save)) {
            const auto name = item.path().filename();
            if (fs::exists(next / name) || reserved(item.path())) {
                continue;
            }
            const auto type = item.symlink_status().type();
            if (type != fs::file_type::regular && type != fs::file_type::directory) {
                throw fs::filesystem_error("Unexpected live save entry", item.path(),
                                           std::make_error_code(std::errc::invalid_argument));
            }
            moves.push_back({item.path(), old / name});
        }
    }
    plan("sce_sys"); // keep the live marker until the data is installed
    for (const auto& move : moves) {
        fs::rename(move.from, move.to);
        ++completed;
    }
    completed = 0; // Committed. Cleanup can now discard the previous generation.
    return true;
}
} // namespace Detail
} // namespace Libraries::SaveData::Backup
