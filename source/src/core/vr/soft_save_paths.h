// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once
#include <filesystem>
#include <stdexcept>
#include <string>

namespace VR::SoftSave {
// Shared with the launchers (Linux launcher.py uses the same process exit code).
inline constexpr int RecoveryExitCode = 86;

// A save home's own archive (snapshots, recovery backups, the restore journal), beside it
// (2026-10-31 review: homes side by side, Saves/homeA and Saves/homeB, shared Saves/soft_save and
// loaded and recovered each other's saves): "soft_save" beside a home named "home" (the launcher's
// and the trial's), else "soft_save_<its name>". Folders side by side never share a name, so never
// an archive. Empty for a home with no name or one named like an archive (it could be another
// home's): no soft save there.
inline std::filesystem::path Archive(const std::filesystem::path& home) {
    const auto name = home.filename();
    auto lower = name.native();
    for (auto& c : lower)
        if (c >= 'A' && c <= 'Z')
            c = static_cast<std::filesystem::path::value_type>(c - 'A' + 'a');
    if (name.empty() || lower.starts_with(std::filesystem::path("soft_save").native()))
        return {};
    auto archive = home.parent_path() / "soft_save";
    if (name != "home") {
        archive += "_";
        archive += name.native();
    }
    return archive;
}

// The old implementation always copied user 1000's CUSA00207 files. Only that
// exact save can safely reuse its unlabelled snapshots and pending journal.
struct SaveLocation {
    std::string user, title;

    bool Valid() const {
        return !user.empty() && user.size() <= 10 &&
               user.find_first_not_of("0123456789") == std::string::npos &&
               title.size() == 9 && title.starts_with("CUSA") &&
               title.find_first_not_of("0123456789", 4) == std::string::npos;
    }
    std::filesystem::path Folder() const {
        if (!Valid())
            return {};
        return std::filesystem::path(user) / "savedata" / title / "SPRJ0005";
    }
    // Also stored in the checksummed slot record. Only the original target
    // accepts the old format without a key.
    std::string Key() const {
        return user == "1000" && title == "CUSA00207" ? "" : user + "_" + title;
    }
    std::filesystem::path History(const std::filesystem::path& home) const {
        if (!Valid())
            return {};
        auto root = Archive(home);
        if (const auto key = Key(); !root.empty() && !key.empty())
            root /= key;
        return root;
    }
};

// For a save home whose real path cannot be resolved (canonical failed): whether a restore
// journal waits beside its plain path. Fails closed: an error that hides the answer throws,
// so a pending recovery is never skipped (12-14 review).
inline bool PendingBesideUnresolvedHome(const std::filesystem::path& home,
                                        const SaveLocation& location) {
    namespace fs = std::filesystem;
    const auto archive = location.History(fs::absolute(home));
    if (archive.empty())
        return false;
    std::error_code ec;
    const auto type = fs::symlink_status(archive / "restore_pending", ec).type();
    if (type == fs::file_type::not_found)
        return false;
    if (ec)
        throw fs::filesystem_error("Cannot check for a pending soft-save recovery", archive, ec);
    return true;
}

// A manual restore supersedes a pending rollback only for the same save home
// and title. Never follow a redirected journal or discard it for an empty save.
inline std::filesystem::path ManualRestoreJournal(const std::filesystem::path& home,
                                                  const SaveLocation& location,
                                                  const std::filesystem::path& staged_title) {
    namespace fs = std::filesystem;
    // A home whose real path cannot be resolved has no soft save (the game's own startup rule):
    // only a journal beside its plain path still matters (12-14 review).
    std::error_code ec;
    const auto resolved = fs::canonical(home, ec);
    if (ec) {
        if (!PendingBesideUnresolvedHome(home, location))
            return {};
        throw std::runtime_error(
            "Cannot resolve the save folder of a pending soft-save recovery. Restore cancelled.");
    }
    const auto archive = location.History(resolved);
    if (archive.empty())
        return {};
    const auto journal = archive / "restore_pending";
    const auto type = fs::symlink_status(journal).type();
    if (type == fs::file_type::not_found)
        return {};
    if (type != fs::file_type::regular || fs::canonical(journal) != journal)
        throw std::runtime_error("Invalid soft-save recovery journal. Restore cancelled.");
    const auto save = staged_title / "SPRJ0005";
    if (!fs::is_regular_file(save / "userdata0010") ||
        fs::file_size(save / "userdata0010") != 0x40000)
        throw std::runtime_error("Backup lacks complete Bloodborne system data. Restore cancelled.");
    for (int i = 0; i < 10; ++i) {
        const auto file = save / ("userdata000" + std::to_string(i));
        if (fs::is_regular_file(file) && fs::file_size(file) == 0x140000)
            return journal;
    }
    throw std::runtime_error("Backup lacks a complete hunter. Restore cancelled.");
}
} // namespace VR::SoftSave
