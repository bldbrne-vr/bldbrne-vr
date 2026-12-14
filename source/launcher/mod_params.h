// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
// LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
// changes under the same licence, and release any model trained on this file as it requires.
#pragma once

#include <map>
#include <set>
#include <miniz.h>
#include "core/vr/kos_lights_data.h"
#include "core/vr/tpf_patch.h"

// Three-way merge against the installed game. Only split fixed, matching PARAM layouts.
// Keep the installed binder's index, names and hash table. Only change payloads.
namespace Launcher::Mods::Params {
using Bytes = std::vector<std::uint8_t>;
using View = std::span<const std::uint8_t>;
namespace K = VR::KosLights;
namespace T = VR::TpfPatch;
constexpr size_t MaxPacked = 32u << 20, MaxUnpacked = 48u << 20;

struct Table {
    K::Entry entry;
    std::string name;
    std::int32_t id;
};
struct Archive {
    T::Dcx dcx{};
    Bytes data;
    std::vector<Table> tables;

    bool Decode(View packed) {
        tables.clear();
        const auto header = T::ParseDcx(packed);
        if (!header || packed.size() > MaxPacked || header->unpacked > MaxUnpacked ||
            header->dcs != 24 || header->stream != 76 || !header->packed ||
            T::BigEndian(packed, 72) != 8 || std::memcmp(packed.data() + 36, "DCP\0DFLT", 8) != 0)
            return false;
        dcx = *header;
        data.resize(dcx.unpacked);
        mz_ulong len = dcx.unpacked;
        if (mz_uncompress(data.data(), &len, packed.data() + dcx.stream, dcx.packed) != MZ_OK ||
            len != dcx.unpacked)
            return false;
        std::int32_t count{};
        std::int64_t stride{};
        std::uint64_t start{};
        if (!K::Bnd4Headers(data, count, stride) || stride != 36 || data[9] != 0 ||
            data[0x30] != 1 || data[0x31] != 0x74 || data[0x32] != 0 ||
            !K::ReadAt(data, 0x28, start) || start > data.size())
            return false;
        const size_t index_end = 64 + size_t(count) * 36;
        std::set<std::string> names;
        std::set<std::int32_t> ids;
        if (start < index_end)
            return false;
        size_t previous = start;
        for (int i = 0; i < count; ++i) {
            const size_t at = 64 + size_t(i) * 36;
            auto e = K::EntryAt(data, at);
            std::uint32_t pos{};
            std::int32_t id{};
            if (!e || e->offset < previous || data[at] != 0x40 || !K::ReadAt(data, at + 28, id) ||
                !ids.insert(id).second || !K::ReadAt(data, at + 32, pos) || pos < index_end ||
                pos >= start)
                return false;
            std::string name;
            for (; pos + 1 < start && (data[pos] || data[pos + 1]); pos += 2) {
                if (data[pos + 1] || data[pos] < 32 || data[pos] > 126 || name.size() >= 512)
                    return false;
                name += char(data[pos]);
            }
            if (pos + 1 >= start)
                return false;
            name.erase(0, name.find_last_of("/\\") + 1);
            if (!name.ends_with(".param") || !names.insert(name).second)
                return false;
            // Some shipped tables repeat row IDs. They are opaque here. Check the row
            // directory and its offsets without sorting or interpreting any rows.
            const auto param = K::EntryData(data, *e);
            std::uint16_t rows{};
            if (param.size() < 64 || param[44] != 0 || param[45] != 4 ||
                !K::ReadAt(param, 10, rows) || 64u + rows * 24u > param.size())
                return false;
            for (size_t r = 0; r < rows; ++r) {
                std::uint64_t offset{}, label{};
                if (!K::ReadAt(param, 72 + r * 24, offset) || offset < 64u + rows * 24u ||
                    offset >= param.size() || !K::ReadAt(param, 80 + r * 24, label) ||
                    label >= param.size())
                    return false;
            }
            tables.push_back({*e, std::move(name), id});
            previous = e->offset + size_t(e->size);
        }
        return data.size() - previous < 16;
    }
    View Payload(size_t i) const {
        return K::EntryData(data, tables[i].entry);
    }
    bool Matches(const Archive& base) const {
        if (tables.size() != base.tables.size() ||
            std::memcmp(data.data() + 0x18, base.data.data() + 0x18, 8) != 0)
            return false;
        for (size_t i = 0; i < tables.size(); ++i) {
            if (tables[i].id != base.tables[i].id || tables[i].name != base.tables[i].name ||
                !std::ranges::equal(Payload(i).subspan(12, 36), base.Payload(i).subspan(12, 36)))
                return false;
        }
        return true;
    }
};

struct Merge {
    Archive base;
    Bytes header;
    std::vector<Bytes> edits;
    std::vector<std::string> providers, conflicts;
    std::vector<size_t> owners;
    std::vector<std::vector<size_t>> row_owners;
    size_t changed{}, total{}, combined_rows{};
    // Tables two mods change in ways rows cannot combine (Resolve then takes the winner's whole
    // file), and whether Start took the base.
    std::vector<std::string> unsafe;
    bool started{};
    bool Started() const {
        return started;
    }

    bool Start(const Bytes& packed) {
        if (!edits.empty() || !base.Decode(packed))
            return false;
        header.assign(packed.begin(), packed.begin() + base.dcx.stream);
        edits.resize(base.tables.size());
        owners.resize(edits.size());
        row_owners.resize(edits.size());
        started = true;
        return true;
    }
    // Require identical headers, row directories, string data and a complete fixed-stride
    // payload with unique ids. Check all boundaries before making even a single change.
    bool CombineRows(size_t table, View next, size_t provider) {
        const View original = base.Payload(table);
        auto& output = edits[table];
        if (next.size() != original.size() || output.size() != original.size())
            return false;
        std::string why;
        auto rows = K::ParamRows(original, why);
        if (!rows || rows->size() < 2)
            return false;
        const size_t first = 64 + 24 * rows->size();
        std::uint32_t strings{};
        std::uint64_t payload{};
        if (!K::ReadAt(original, 0, strings) || !K::ReadAt(original, 48, payload) ||
            payload != first || strings <= first || strings > original.size() ||
            (strings - first) % rows->size() != 0)
            return false;
        const size_t stride = (strings - first) / rows->size();
        for (size_t r = 0; r < rows->size(); ++r) {
            const auto& row = (*rows)[r];
            if (row.data != first + r * stride || (row.name && row.name < strings))
                return false;
        }
        const auto compatible = [&](View v) {
            return std::ranges::equal(original.first(first), v.first(first)) &&
                   std::ranges::equal(original.subspan(strings), v.subspan(strings));
        };
        if (!compatible(output) || !compatible(next))
            return false;

        auto& owner = row_owners[table];
        if (owner.empty())
            owner.assign(rows->size(), owners[table]);
        // One summary per winner, even for mods touching thousands of the same rows.
        struct Overlap {
            size_t count{};
            std::int32_t first_id{};
        };
        std::map<size_t, Overlap> overlaps;
        for (size_t r = 0; r < rows->size(); ++r) {
            const size_t at = first + r * stride;
            const auto incoming = next.subspan(at, stride);
            const auto vanilla = original.subspan(at, stride);
            auto chosen = std::span(output).subspan(at, stride);
            if (std::ranges::equal(incoming, vanilla) || std::ranges::equal(incoming, chosen))
                continue;
            if (std::ranges::equal(chosen, vanilla)) {
                std::ranges::copy(incoming, chosen.begin());
                owner[r] = provider;
                ++combined_rows;
            } else {
                auto& conflict = overlaps[owner[r]];
                if (!conflict.count++)
                    conflict.first_id = (*rows)[r].id;
            }
        }
        for (const auto& [winner, overlap] : overlaps) {
            auto message = base.tables[table].name + " row " + std::to_string(overlap.first_id);
            if (overlap.count > 1)
                message += " and " + std::to_string(overlap.count - 1) + " more";
            conflicts.push_back(message + " uses " + providers[winner] + " over " +
                                providers[provider]);
        }
        return true;
    }
    // Providers are visited in descending priority. Equal edits coalesce.
    bool Add(const Bytes& packed, const std::string& mod) {
        Archive other;
        if (!other.Decode(packed) || !other.Matches(base))
            return false;
        const size_t provider = providers.size();
        providers.push_back(mod);
        for (size_t i = 0; i < edits.size(); ++i) {
            const auto data = other.Payload(i);
            if (std::ranges::equal(data, base.Payload(i)))
                continue;
            if (edits[i].empty()) {
                if (data.size() > MaxUnpacked - total)
                    return false;
                total += data.size();
                ++changed;
                edits[i].assign(data.begin(), data.end());
                owners[i] = provider;
            } else if (!std::ranges::equal(data, edits[i]) && !CombineRows(i, data, provider)) {
                const auto winner =
                    row_owners[i].empty() ? providers[owners[i]] : "higher-priority data";
                conflicts.push_back(base.tables[i].name + " uses " + winner + " over " + mod +
                                    " (cannot safely combine rows)");
                unsafe.push_back(base.tables[i].name);
            }
        }
        return true;
    }
    View Selected(size_t i) const {
        return edits[i].empty() ? base.Payload(i) : View(edits[i]);
    }
    Bytes Pack() const {
        // Rebuild in one pass, retaining the base header. Bound growth before allocating.
        if (edits.empty())
            return {};
        size_t size = base.tables.front().entry.offset;
        for (size_t i = 0; i < edits.size(); ++i) {
            size = (size + 15) & ~size_t(15);
            if (size + Selected(i).size() > MaxUnpacked)
                return {};
            size += Selected(i).size();
        }
        Bytes out;
        out.reserve(size);
        out.insert(out.end(), base.data.begin(),
                   base.data.begin() + base.tables.front().entry.offset);
        for (size_t i = 0; i < edits.size(); ++i) {
            const auto data = Selected(i);
            const auto at = base.tables[i].entry.header;
            out.resize((out.size() + 15) & ~size_t(15), 0);
            K::PutAt<std::int64_t>(out, at + 8, data.size());
            K::PutAt<std::int64_t>(out, at + 16, data.size());
            K::PutAt<std::uint32_t>(out, at + 24, static_cast<uint32_t>(out.size()));
            out.insert(out.end(), data.begin(), data.end());
        }
        mz_ulong len = std::min<mz_ulong>(MaxPacked, mz_compressBound(static_cast<mz_ulong>(size)));
        Bytes stream(len);
        if (mz_compress2(stream.data(), &len, out.data(), static_cast<mz_ulong>(size), 4) !=
                MZ_OK ||
            len > MaxPacked - header.size())
            return {};
        stream.resize(len);
        auto result = T::RebuildDcx(header, base.dcx, stream, static_cast<uint32_t>(size));
        Bytes{}.swap(out);
        Bytes{}.swap(stream);
        Archive verify;
        if (!verify.Decode(result) || !verify.Matches(base))
            return {};
        for (size_t i = 0; i < edits.size(); ++i)
            if (!std::ranges::equal(verify.Payload(i), Selected(i)))
                return {};
        return result;
    }
};
} // namespace Launcher::Mods::Params
