// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <bitset>
#include <charconv>
#include <cstdio>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#ifdef _WIN32
#include <io.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

#include "core/vr/coop_pickup.h"
#include "core/vr/soft_save_backup.h"
#include "core/vr/soft_save_paths.h"

namespace VR::CoopPickup {
// The complete edition can report the base APP_VER alongside the patched VERSION.
constexpr std::string_view PickupVersion(std::string_view app, std::string_view content) {
    return app == "01.00" && content == "01.09" ? content : app;
}

// Private test homes only. One trial directory per hunter and playthrough.
// A marker is a veto, NEVER an instruction to mint an item or set a save flag.
// Even a torn/empty marker is spent. No pointer, network ID or item count is
// used as a persistent identity. No writes inside the game's save directory.
// The supply index covers only type-5 map pickups. Validate this index against
// the game's mode-0 tree before every journey. In mode 1 the visible block
// must be an overlay outside the saved pool (NightwatchCoop event_flags.md).
constexpr size_t PoolBytes = 1200 * 125;
constexpr size_t PoolOffset(u32 flag) {
    constexpr std::array maps{210, 211, 220, 230, 240, 241, 242, 250, 260,
                              270, 280, 290, 320, 330, 340, 350, 360};
    const int map = (flag / 10000) % 1000;
    const auto pos = std::find(maps.begin(), maps.end(), map);
    if (flag / 10000000 != 5 || pos == maps.end())
        return PoolBytes;
    return (73 + 115 * ((flag / 1000) % 10) + (pos - maps.begin())) * 125;
}

struct Pool {
    u64 manager{}, base{};
    bool operator==(const Pool&) const = default;
    bool Matches(u32 flag, u64 visible, bool guest) const {
        const size_t offset = PoolOffset(flag);
        if (!manager || !base || !visible || base > UINT64_MAX - PoolBytes || offset >= PoolBytes ||
            !Find(flag))
            return false;
        return guest ? (visible <= UINT64_MAX - 125 &&
                        (visible >= base + PoolBytes || (visible < base && base - visible >= 125)))
                     : visible == base + offset;
    }
};

// Returns false on an invalid span or a previous claim. Set one bit only,
// preserving neighbouring pickups, after the native inventory delta is confirmed.
inline bool ClaimBit(std::span<u8> bytes, u32 flag) {
    const size_t offset = PoolOffset(flag);
    if (bytes.size() != PoolBytes || offset >= PoolBytes || !Find(flag))
        return false;
    const u32 bit = flag % 1000;
    const auto mask = static_cast<u8>(0x80u >> (bit % 8));
    std::atomic_ref<u8> cell(bytes[offset + bit / 8]);
    return !(cell.fetch_or(mask) & mask);
}

class Trial {
    using Bits = std::bitset<Catalog.size()>;
    std::filesystem::path journal;
    Bits spent, home_clear;
    // One slot per multiple of ten in the supported type-5 pickup blocks.
    static constexpr size_t GearSlots = 17 * 10 * 100;
    static constexpr size_t GearIndex(u32 flag) {
        const size_t offset = PoolOffset(flag);
        if (flag < 52'200'000 || flag >= 53'610'000 || flag / 10'000 == 5290)
            return GearSlots;
        if (flag % 10 || offset >= PoolBytes)
            return GearSlots;
        const size_t group = offset / 125 - 73;
        return ((group / 115) * 17 + group % 115) * 100 + flag % 1000 / 10;
    }
    std::bitset<GearSlots> gear;
    bool pickup_audit{};
    Character owner{};
    int slot{-1};
    bool armed{}, cleric_spent{}, cleric_audit{};
    bool save_dispatch_ready{};
    bool launcher_backed{};

    static bool Reserve(const std::filesystem::path& file) {
#ifdef _WIN32
        FILE* out = _wfopen(file.c_str(), L"wbx");
#else
        FILE* out = std::fopen(file.c_str(), "wbx");
#endif
        if (!out)
            return false;
        bool ok = std::fputs("reserved\n", out) >= 0 && std::fflush(out) == 0;
#ifdef _WIN32
        ok = ok && _commit(_fileno(out)) == 0;
#else
        ok = ok && fsync(fileno(out)) == 0;
#endif
        if (std::fclose(out) != 0 || !ok)
            return false;
#ifndef _WIN32
        const int dir = open(file.parent_path().c_str(), O_RDONLY | O_DIRECTORY);
        if (dir < 0)
            return false;
        const int result = fsync(dir);
        if (close(dir) != 0 || result != 0)
            return false;
#endif
        return true;
    }

    std::filesystem::path Marker(size_t i) const {
        return journal / std::to_string(Catalog[i].Flag());
    }

public:
    // Called once, after recovery and before the eboot is loaded. A restart
    // always recovers vetoes, even with sharing or the experiment switched off.
    bool Start(const std::filesystem::path& home, const SoftSave::SaveLocation& location,
               bool enable, const char* fresh_backup = nullptr) {
        namespace fs = std::filesystem;
        *this = {};
        const auto root = home.parent_path();
        if (home.filename() != "home" || root.filename() != "bbvr-pickup-trial" ||
            !location.Valid() || location.title != "CUSA00207")
            return true;
        const auto dir = root / ("receipts-" + location.user + "-" + location.title);
        if (fs::symlink_status(dir).type() == fs::file_type::not_found)
            return true;
        if (!fs::is_directory(dir) || fs::canonical(dir) != dir)
            return false;
        for (int n = 0; n < 10; ++n) {
            const auto path = dir / ("slot-" + std::to_string(n));
            if (fs::symlink_status(path).type() == fs::file_type::not_found)
                continue;
            if (slot >= 0 || !fs::is_directory(path) || fs::canonical(path) != path)
                return false;
            journal = path;
            slot = n;
        }
        if (slot < 0)
            return false;
        for (size_t i = 0; i < Catalog.size(); ++i) {
            if (fs::symlink_status(Marker(i)).type() != fs::file_type::not_found)
                spent.set(i);
        }
        for (const auto& entry : fs::directory_iterator(journal)) {
            const auto name = entry.path().filename().string();
            if (!name.starts_with("gear-"))
                continue;
            u32 flag{};
            const auto end = name.data() + name.size();
            const auto parsed = std::from_chars(name.data() + 5, end, flag);
            if (parsed.ec != std::errc{} || parsed.ptr != end || GearIndex(flag) >= GearSlots ||
                Find(flag))
                return false;
            gear.set(GearIndex(flag));
        }
        pickup_audit = enable && spent.any();
        cleric_spent =
            fs::symlink_status(journal / "cleric-beast").type() != fs::file_type::not_found;
        cleric_audit = enable && cleric_spent;
        const auto file = home / location.Folder() / ("userdata000" + std::to_string(slot));
        std::error_code ec;
        armed = enable && fs::canonical(home) == home && fs::file_size(file, ec) == 0x140000 &&
                !ec && fs::file_size(home / location.Folder() / "userdata0010", ec) == 0x40000 &&
                !ec;
        if (armed) {
            // The baseline remains untouched. Never use the launcher's cached
            // restart token to authorize a changed save.
            const auto baseline = root / "prelaunch_home";
            const auto folder = location.Folder();
            armed = SoftSave::BackupFolder(home, baseline, folder) == baseline &&
                    SoftSave::BackupHolds(baseline, folder) &&
                    (SoftSave::BackupMatches(home, baseline, folder) ||
                     (fresh_backup && *fresh_backup &&
                      SoftSave::BackupMatches(home, fresh_backup, folder)));
        }
        if (armed) {
            for (const auto& entry : fs::recursive_directory_iterator(home / location.Folder())) {
                if (entry.is_regular_file() && entry.hard_link_count() != 1) {
                    armed = false;
                    break;
                }
            }
        }
        return true;
    }

    // CUSA03173 and the original release share the CUSA00207 save namespace.
    // Only the audited game can issue new grants. Keep vetoes on other builds.
    void CheckBuild(std::string_view serial, std::string_view version) {
        const bool supported = serial == "CUSA03173" && (version == "01.09" || version == "1.09");
        armed = armed && supported;
        cleric_audit = cleric_audit && supported;
        pickup_audit = pickup_audit && supported;
    }
    bool Active() const {
        return slot >= 0;
    }
    bool NeedsPickupGuard() const {
        return spent.any() || gear.any();
    }
    // A launcher backup covers the whole save, without enabling any journal grants.
    // Never relax a private trial's single-slot restriction, even on a second launch.
    bool VerifyLauncher(const std::filesystem::path& home, const SoftSave::SaveLocation& location,
                        const char* backup) {
        launcher_backed = false;
        if (Active() || !location.Valid() || location.title != "CUSA00207" || home.empty() ||
            home.parent_path().filename() == "bbvr-pickup-trial" || !backup || !*backup)
            return false;
        try {
            const auto folder = location.Folder();
            if (!SoftSave::BackupMatches(home, backup, folder))
                return false;
            for (const auto& entry : std::filesystem::recursive_directory_iterator(home / folder)) {
                if (entry.is_regular_file() && entry.hard_link_count() != 1)
                    return false;
            }
            launcher_backed = true;
        } catch (const std::filesystem::filesystem_error&) {
            return false;
        }
        return true;
    }
    bool LauncherBacked() const {
        return launcher_backed;
    }
    bool AllowsSharing(const Character& who, u64 current_mount) const {
        return (!Active() && !launcher_backed) ||
               (who.Valid() && (launcher_backed || who.slot == slot) && current_mount &&
                who.mount == current_mount);
    }
    bool Armed() const {
        return armed;
    }
    bool ForSlot(s32 current) const {
        return armed && current == slot;
    }
    // Pickup installs before the pre-save hook. A valid backup and save
    // mount alone do not guarantee we can ask the game to persist a pickup.
    void SaveDispatchInstalled() {
        save_dispatch_ready = true;
    }
    bool CanCollectPersonal(s32 current, u64 mount) const {
        return save_dispatch_ready && mount &&
               (ForSlot(current) || (launcher_backed && current >= 0 && current < 10));
    }
    bool AuditPickups() const {
        return pickup_audit;
    }
    bool ObserveSlot(s32 current) const {
        return (armed || pickup_audit) && current == slot;
    }
    bool AuditCleric() const {
        return cleric_audit;
    }
    bool AuditSlot(s32 current) const {
        return cleric_audit && current == slot;
    }
    bool CanReserveCleric(s32 current) const {
        return ForSlot(current) && !cleric_spent;
    }
    bool ReserveEquipment(s32 current, u32 flag) {
        const size_t index = GearIndex(flag);
        if (!ForSlot(current) || Find(flag) || index >= GearSlots || gear[index])
            return false;
        gear.set(index);
        try {
            return std::filesystem::canonical(journal) == journal &&
                   Reserve(journal / ("gear-" + std::to_string(flag)));
        } catch (const std::exception&) {
            return false;
        }
    }
    bool ReserveCleric(s32 current) {
        if (!CanReserveCleric(current))
            return false;
        cleric_spent = true;
        try {
            return std::filesystem::canonical(journal) == journal &&
                   Reserve(journal / "cleric-beast");
        } catch (const std::exception&) {
            return false;
        }
    }
    size_t Eligible() const {
        return home_clear.count();
    }
    size_t Reserved() const {
        return spent.count();
    }
    bool Blocked(s32 current, u32 flag) const {
        if (!Active() || (current != slot && current >= 0 && current <= 9))
            return false;
        if (const auto* item = Find(flag))
            return spent[item - Catalog.data()];
        const size_t index = GearIndex(flag);
        return index < GearSlots && gear[index];
    }
    void Check(const Character& who) {
        if (!owner.SameHunter(who)) {
            home_clear.reset();
        }
        owner = who;
    }
    // Observe a personal flag in a settled, solo home world before trusting
    // the live table of a visitor. A host cannot manufacture this evidence.
    void Observe(size_t i, std::optional<bool> taken) {
        if (armed && owner.Valid() && owner.slot == slot && i < Catalog.size())
            home_clear.set(i, taken == false && !spent[i]);
    }
    bool Ready(const Character& who, size_t i) const {
        return armed && who.Valid() && who == owner && who.slot == slot && i < Catalog.size() &&
               home_clear[i] && !spent[i];
    }
    enum class Result { Deferred, Quarantined, Delivered };
    template <class Validate, class Add, class Verify>
    Result Deliver(const Character& who, size_t i, Validate validate, Add add, Verify verify) {
        if (!Ready(who, i) || !validate())
            return Result::Deferred;
        spent.set(i);
        try {
            if (std::filesystem::canonical(journal) != journal || !Reserve(Marker(i)))
                return Result::Quarantined;
        } catch (const std::exception&) {
            return Result::Quarantined;
        }
        // Disk I/O may have taken time. Recheck admission, character and
        // inventory immediately before the only native add.
        if (!validate() || !add() || !verify())
            return Result::Quarantined;
        return Result::Delivered;
    }
};

// Bound before startup. The item checker owns pickup reservations. The
// pre-save callback owns the separate boss reservation on the main thread.
// The save-data thread publishes mount identity separately.
inline bool (*boss_tick)(){};
inline Trial trial;

// Reopening the same save is normal. A different /savedata0 invalidates
// the visit even when the prepared home reappears between two game ticks.
// Odd values identify consecutive periods of matching mounts.
class TrialMount {
    std::atomic<u64> generation{};

public:
    void Publish(bool matches) {
        u64 old = generation.load();
        while (static_cast<bool>(old & 1) != matches) {
            if (generation.compare_exchange_weak(old, old + 1))
                return;
        }
    }
    u64 Current() const {
        const auto value = generation.load();
        return (value & 1) ? value : 0;
    }
};
inline TrialMount trial_mount;
} // namespace VR::CoopPickup
