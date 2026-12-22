// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <cstring>
#include <ranges>

#include "common/assert.h"
#include "common/io_file.h"
#include "common/logging/log.h"
#include "core/file_format/psf.h"
#include "core/file_sys/save_write.h"

static const std::unordered_map<std::string_view, u32> psf_known_max_sizes = {
    {"ACCOUNT_ID", 8},  {"CATEGORY", 4},  {"DETAIL", 1024},       {"FORMAT", 4},
    {"MAINTITLE", 128}, {"PARAMS", 1024}, {"SAVEDATA_BLOCKS", 8}, {"SAVEDATA_DIRECTORY", 32},
    {"SUBTITLE", 128},  {"TITLE_ID", 12},
};
static inline u32 get_max_size(std::string_view key, u32 default_value) {
    if (const auto& v = psf_known_max_sizes.find(key); v != psf_known_max_sizes.end()) {
        return v->second;
    }
    return default_value;
}

bool PSF::Open(const std::filesystem::path& filepath) {
    using namespace std::chrono;
    Common::FS::IOFile file(filepath, Common::FS::FileAccessMode::Read);
    if (!file.IsOpen()) {
        return false;
    }

    const u64 psfSize = file.GetSize();
    if (psfSize < sizeof(PSFHeader)) {
        // Cut short (a PC crash as a save's was being written): no reason to stop the game.
        LOG_ERROR(Core, "SFO file at {} is {} bytes: not read", filepath.string(), psfSize);
        return false;
    }
    std::vector<u8> psf(psfSize);
    if (!file.Seek(0) || file.Read(psf) != psf.size()) {
        return false;
    }
    if (!Open(psf)) {
        return false;
    }
    std::error_code ec;
    const auto t = std::filesystem::last_write_time(filepath, ec);
    if (!ec) {
        const auto age = std::filesystem::file_time_type::clock::now() - t;
        last_write = system_clock::now() - duration_cast<system_clock::duration>(age);
    }
    return true;
}

bool PSF::Open(const std::vector<u8>& psf_buffer) {
    // A power loss can leave a complete header but only part of any later table.
    // Publish entries together so recovery never sees a partially parsed SFO.
    if (psf_buffer.size() < sizeof(PSFHeader)) {
        return false;
    }
    const u8* bytes = psf_buffer.data();
    PSFHeader header{};
    std::memcpy(&header, bytes, sizeof(header));
    const size_t keys = header.key_table_offset;
    const size_t values = header.data_table_offset;
    const size_t count = header.index_table_entries;
    if (header.magic != PSF_MAGIC ||
        (header.version != PSF_VERSION_1_1 && header.version != PSF_VERSION_1_0) ||
        keys < sizeof(header) || keys > values || values > psf_buffer.size() ||
        count > (keys - sizeof(header)) / sizeof(PSFRawEntry)) {
        return false;
    }

    PSF parsed;
    parsed.last_write = last_write;
    parsed.entry_list.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        PSFRawEntry raw{};
        std::memcpy(&raw, bytes + sizeof(header) + i * sizeof(raw), sizeof(raw));
        const size_t key = raw.key_offset;
        const size_t offset = raw.data_offset;
        const size_t len = raw.param_len;
        const size_t capacity = raw.param_max_len;
        if (key >= values - keys || offset > psf_buffer.size() - values ||
            len > capacity || capacity > psf_buffer.size() - values - offset) {
            return false;
        }
        const auto* name = reinterpret_cast<const char*>(bytes + keys + key);
        if (!*name || !std::memchr(name, 0, values - keys - key)) {
            return false;
        }
        const u8* data = bytes + values + offset;
        const auto fmt = static_cast<PSFEntryFmt>(raw.param_fmt.Raw());
        switch (fmt) {
        case PSFEntryFmt::Binary:
            parsed.map_binaries.emplace(i, std::vector<u8>(data, data + len));
            break;
        case PSFEntryFmt::Text:
            if (!std::memchr(data, 0, len)) {
                return false;
            }
            parsed.map_strings.emplace(i, reinterpret_cast<const char*>(data));
            break;
        case PSFEntryFmt::Integer: {
            if (len != sizeof(s32)) {
                return false;
            }
            s32 value;
            std::memcpy(&value, data, sizeof(value));
            parsed.map_integers.emplace(i, value);
            break;
        }
        default:
            return false;
        }
        parsed.entry_list.push_back({name, fmt, raw.param_max_len});
    }
    *this = std::move(parsed);
    return true;
}

bool PSF::Encode(const std::filesystem::path& filepath) const {
    const auto bytes = Encode();
    const bool ok = Core::FileSys::ReplaceSaveMetadata(filepath, [&](const auto& temp) {
        Common::FS::IOFile file(temp, Common::FS::FileAccessMode::Create);
        return file.IsOpen() && file.Write(bytes) == bytes.size() && file.Commit();
    });
    if (ok) {
        last_write = std::chrono::system_clock::now();
    } else {
        LOG_ERROR(Core, "Failed to save PSF file {}", filepath.string());
    }
    return ok;
}

std::vector<u8> PSF::Encode() const {
    std::vector<u8> psf_buffer;
    Encode(psf_buffer);
    return psf_buffer;
}

void PSF::Encode(std::vector<u8>& psf_buffer) const {
    psf_buffer.resize(sizeof(PSFHeader) + sizeof(PSFRawEntry) * entry_list.size());

    {
        auto& header = *(PSFHeader*)psf_buffer.data();
        header.magic = PSF_MAGIC;
        header.version = PSF_VERSION_1_1;
        header.index_table_entries = entry_list.size();
    }

    const size_t key_table_offset = psf_buffer.size();
    ((PSFHeader*)psf_buffer.data())->key_table_offset = key_table_offset;
    for (size_t i = 0; i < entry_list.size(); i++) {
        auto& raw_entry = ((PSFRawEntry*)(psf_buffer.data() + sizeof(PSFHeader)))[i];
        const Entry& entry = entry_list[i];
        raw_entry.key_offset = psf_buffer.size() - key_table_offset;
        raw_entry.param_fmt.FromRaw(static_cast<u16>(entry.param_fmt));
        raw_entry.param_max_len = entry.max_len;
        std::ranges::copy(entry.key, std::back_inserter(psf_buffer));
        psf_buffer.push_back(0); // NULL terminator
    }

    const size_t data_table_offset = psf_buffer.size();
    ((PSFHeader*)psf_buffer.data())->data_table_offset = data_table_offset;
    for (size_t i = 0; i < entry_list.size(); i++) {
        if (psf_buffer.size() % 4 != 0) {
            std::ranges::fill_n(std::back_inserter(psf_buffer), 4 - psf_buffer.size() % 4, 0);
        }
        auto& raw_entry = ((PSFRawEntry*)(psf_buffer.data() + sizeof(PSFHeader)))[i];
        const Entry& entry = entry_list[i];
        raw_entry.data_offset = psf_buffer.size() - data_table_offset;

        s32 additional_padding = s32(raw_entry.param_max_len);

        switch (entry.param_fmt) {
        case PSFEntryFmt::Binary: {
            const auto& value = map_binaries.at(i);
            raw_entry.param_len = value.size();
            additional_padding -= s32(raw_entry.param_len);
            std::ranges::copy(value, std::back_inserter(psf_buffer));
        } break;
        case PSFEntryFmt::Text: {
            const auto& value = map_strings.at(i);
            raw_entry.param_len = value.size() + 1;
            additional_padding -= s32(raw_entry.param_len);
            std::ranges::copy(value, std::back_inserter(psf_buffer));
            psf_buffer.push_back(0); // NULL terminator
        } break;
        case PSFEntryFmt::Integer: {
            const auto& value = map_integers.at(i);
            raw_entry.param_len = sizeof(s32);
            additional_padding -= s32(raw_entry.param_len);
            const auto value_bytes = reinterpret_cast<const u8*>(&value);
            std::ranges::copy(value_bytes, value_bytes + sizeof(s32),
                              std::back_inserter(psf_buffer));
        } break;
        default:
            UNREACHABLE_MSG("Unknown PSF entry format");
        }
        ASSERT_MSG(additional_padding >= 0, "PSF entry max size mismatch");
        std::ranges::fill_n(std::back_inserter(psf_buffer), additional_padding, 0);
    }
}

std::optional<std::span<const u8>> PSF::GetBinary(std::string_view key) const {
    const auto& [it, index] = FindEntry(key);
    if (it == entry_list.end() || it->param_fmt != PSFEntryFmt::Binary) {
        return {};
    }
    return std::span{map_binaries.at(index)};
}

std::optional<std::string_view> PSF::GetString(std::string_view key) const {
    const auto& [it, index] = FindEntry(key);
    if (it == entry_list.end() || it->param_fmt != PSFEntryFmt::Text) {
        return {};
    }
    return std::string_view{map_strings.at(index)};
}

std::optional<s32> PSF::GetInteger(std::string_view key) const {
    const auto& [it, index] = FindEntry(key);
    if (it == entry_list.end() || it->param_fmt != PSFEntryFmt::Integer) {
        return {};
    }
    return map_integers.at(index);
}

void PSF::AddBinary(std::string key, std::vector<u8> value, bool update) {
    auto [it, index] = FindEntry(key);
    bool exist = it != entry_list.end();
    if (exist && !update) {
        LOG_ERROR(Core, "PSF: Tried to add binary key that already exists: {}", key);
        return;
    }
    if (exist) {
        ASSERT_MSG(it->param_fmt == PSFEntryFmt::Binary, "PSF: Change format is not supported");
        it->max_len = get_max_size(key, value.size());
        map_binaries.at(index) = std::move(value);
        return;
    }
    Entry& entry = entry_list.emplace_back();
    entry.max_len = get_max_size(key, value.size());
    entry.key = std::move(key);
    entry.param_fmt = PSFEntryFmt::Binary;
    map_binaries.emplace(entry_list.size() - 1, std::move(value));
}

void PSF::AddBinary(std::string key, uint64_t value, bool update) {
    std::vector<u8> data(8);
    std::memcpy(data.data(), &value, 8);
    return AddBinary(std::move(key), std::move(data), update);
}

void PSF::AddString(std::string key, std::string value, bool update) {
    auto [it, index] = FindEntry(key);
    bool exist = it != entry_list.end();
    if (exist && !update) {
        LOG_ERROR(Core, "PSF: Tried to add string key that already exists: {}", key);
        return;
    }
    if (exist) {
        ASSERT_MSG(it->param_fmt == PSFEntryFmt::Text, "PSF: Change format is not supported");
        it->max_len = get_max_size(key, value.size() + 1);
        map_strings.at(index) = std::move(value);
        return;
    }
    Entry& entry = entry_list.emplace_back();
    entry.max_len = get_max_size(key, value.size() + 1);
    entry.key = std::move(key);
    entry.param_fmt = PSFEntryFmt::Text;
    map_strings.emplace(entry_list.size() - 1, std::move(value));
}

void PSF::AddInteger(std::string key, s32 value, bool update) {
    auto [it, index] = FindEntry(key);
    bool exist = it != entry_list.end();
    if (exist && !update) {
        LOG_ERROR(Core, "PSF: Tried to add integer key that already exists: {}", key);
        return;
    }
    if (exist) {
        ASSERT_MSG(it->param_fmt == PSFEntryFmt::Integer, "PSF: Change format is not supported");
        it->max_len = sizeof(s32);
        map_integers.at(index) = value;
        return;
    }
    Entry& entry = entry_list.emplace_back();
    entry.key = std::move(key);
    entry.param_fmt = PSFEntryFmt::Integer;
    entry.max_len = sizeof(s32);
    map_integers.emplace(entry_list.size() - 1, value);
}

std::pair<std::vector<PSF::Entry>::iterator, size_t> PSF::FindEntry(std::string_view key) {
    auto entry =
        std::ranges::find_if(entry_list, [&](const auto& entry) { return entry.key == key; });
    return {entry, std::distance(entry_list.begin(), entry)};
}

std::pair<std::vector<PSF::Entry>::const_iterator, size_t> PSF::FindEntry(
    std::string_view key) const {
    auto entry =
        std::ranges::find_if(entry_list, [&](const auto& entry) { return entry.key == key; });
    return {entry, std::distance(entry_list.begin(), entry)};
}
