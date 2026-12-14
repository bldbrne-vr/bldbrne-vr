// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include <mutex>

namespace Libraries::SaveData::Backup {

// Held for a whole backup copy or backup restore (save_backup.cpp). VR soft save takes it while it
// moves a live save folder (its restore and its rollback), so the two never overlap: on Linux the
// folder move would succeed under a running copy and break the backup's last rename (the 12-14
// soft-save review, #5). The backup worker never takes soft save's IO lock, so holding this inside
// that lock cannot deadlock. Header-only so soft save's tests need no save-data library.
inline std::mutex& RunningMutex() {
    static std::mutex mutex;
    return mutex;
}

} // namespace Libraries::SaveData::Backup
