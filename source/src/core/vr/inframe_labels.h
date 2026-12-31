// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <algorithm>
#include <array>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>

#include "core/vr/bloodborne_assets.h"
#include "core/vr/inframe.h"

namespace VR::InFrame {

// The renderer records both eyes serially from one immutable list. They share
// atlas rows and the upload budget, including a failed lookup for this pair.
class LabelCache {
public:
    static constexpr u32 Width = 2048;
    static constexpr u32 Height = 1024;
    static constexpr u32 RowHeight = 64;
    static constexpr u32 MaxUploads = 4;
    struct Row {
        std::string text;
        u32 width{}, height{};
        u64 last_used{};
        bool temporary_font{};
    };

    // Write directly to the mapped RG8 upload. Resolve has checked the bitmap
    // size. The destination covers the union of the old and new atlas rows.
    static void WriteRow(u8* dst, u32 width, u32 height, const Assets::LabelBitmap& bitmap) {
        const size_t stride = size_t{width} * 2;
        const size_t src_stride = size_t{bitmap.width} * 2;
        const u32 rows = std::min(height, bitmap.height);
        if (stride == src_stride) {
            std::memcpy(dst, bitmap.rg.data(), stride * rows);
        } else {
            const size_t used = std::min(stride, src_stride);
            for (u32 y = 0; y < rows; ++y) {
                u8* row = dst + y * stride;
                std::memcpy(row, bitmap.rg.data() + y * src_stride, used);
                if (used < stride) std::memset(row + used, 0, stride - used);
            }
        }
        if (rows < height) std::memset(dst + rows * stride, 0, (height - rows) * stride);
    }

    template <class FontStatus>
    void BeginFrame(FontStatus status) {
        // Sample only during startup, never switch fonts between the two eyes.
        if (font == Assets::LabelFontState::Loading) {
            font = status();
        }
        ++frame;
        uploads = 0;
        resolved.fill(Unresolved);
    }

    const Row& At(int row) const { return rows[static_cast<size_t>(row)]; }

    // The probe is planned before Resolve. A missed or temporary row can still
    // change size when the font arrives, so it cannot bound this draw.
    float StableAspect(const Label& label) const {
        const int hit = Resident(label.utf8.data());
        if (hit < 0) return 0;
        const auto& row = At(hit);
        return row.temporary_font || !row.height ? 0.f : float(row.width) / float(row.height);
    }

    template <class Rasterize, class Upload>
    int Resolve(const RenderList& list, int label, Rasterize rasterize, Upload upload) {
        if (label < 0 || static_cast<u32>(label) >= list.label_count ||
            static_cast<u32>(label) >= MaxLabels) {
            return -1;
        }
        const auto i = static_cast<size_t>(label);
        if (resolved[i] == Unresolved) {
            resolved[i] = Find(list, list.labels[i], rasterize, upload);
        }
        return resolved[i];
    }

private:
    // Only canonical decimal counts at the watch's pixel size. Keep the two
    // coverage channels together. Colour, flash and roll are draw parameters.
    Assets::LabelBitmap* Counter(std::string_view text, u32 px) {
        if (px != 48 || text.empty() || text.size() > 2 || text[0] < '0' || text[0] > '9') {
            return nullptr;
        }
        unsigned n = text[0] - '0';
        if (text.size() == 2) {
            if (!n || text[1] < '0' || text[1] > '9') return nullptr;
            n = n * 10 + (text[1] - '0');
        }
        return &numbers[n];
    }

    int Resident(std::string_view text) const {
        for (u32 i = 0; i < rows.size(); ++i) {
            if (rows[i].text == text) {
                return static_cast<int>(i);
            }
        }
        return -1;
    }

    // On a miss, protect even the labels that haven't been drawn yet. Each
    // retry pins one distinct label from the immutable list for this frame.
    int Replacement(const RenderList& list) {
        const u32 count = std::min(list.label_count, MaxLabels);
        for (u32 attempt = 0; attempt <= count; ++attempt) {
            u32 row = 0;
            for (u32 i = 1; i < rows.size() && rows[row].last_used; ++i) {
                if (rows[i].last_used < rows[row].last_used) row = i;
            }
            auto& candidate = rows[row];
            if (!candidate.last_used) return static_cast<int>(row);
            if (candidate.last_used == frame) return -1;
            const auto matches = [&](const Label& other) {
                return candidate.text == other.utf8.data();
            };
            const auto begin = list.labels.begin();
            if (count <= 1 || std::none_of(begin, begin + count, matches)) {
                return static_cast<int>(row);
            }
            candidate.last_used = frame;
        }
        return -1;
    }

    // An optional font replacement must never displace a newly visible label.
    bool CanRefresh(const RenderList& list) const {
        u32 free = MaxUploads - uploads;
        if (!free) return false;
        if (list.label_count <= free) return true;
        for (u32 i = 0; i < std::min(list.label_count, MaxLabels); ++i) {
            if (resolved[i] == Unresolved && Resident(list.labels[i].utf8.data()) < 0 &&
                --free == 0) {
                return false;
            }
        }
        return true;
    }

    template <class Rasterize, class Upload>
    int Find(const RenderList& list, const Label& label, Rasterize rasterize, Upload upload) {
        const char* chars = label.utf8.data();
        if (!chars[0]) return -1;
        // Watch counters are always one or two bytes. Avoid a general length
        // scan for these, keeping the normal UTF-8 path for longer labels.
        const std::string_view text = chars[1] && chars[2]
                                          ? std::string_view{chars}
                                          : std::string_view{chars, chars[1] ? 2u : 1u};
        const int hit = Resident(text);
        if (hit >= 0) {
            auto& entry = rows[hit];
            const bool refresh = entry.temporary_font && font == Assets::LabelFontState::Ready &&
                                 entry.last_used != frame && CanRefresh(list);
            entry.last_used = frame;
            if (!refresh) return hit;
        } else if (uploads >= MaxUploads) {
            return -1;
        }
        const int row = hit >= 0 ? hit : Replacement(list);
        if (row < 0) return -1;

        Assets::LabelBitmap scratch;
        auto* cached = Counter(text, label.px);
        if (!cached || cached->rg.empty()) {
            if (!rasterize(label.utf8.data(), label.px, scratch) || !scratch.width ||
                !scratch.height || u64{scratch.width} * scratch.height > scratch.rg.size() / 2) {
                return hit; // keep the existing fallback visible if the refresh failed
            }
            // Never pin the temporary fallback font or unusually large glyphs.
            if (cached && scratch.game_font && scratch.rg.size() <= 16 * 1024) {
                *cached = std::move(scratch);
            } else {
                cached = &scratch;
            }
        }
        const u32 width = std::min(cached->width, Width);
        const u32 height = std::min(cached->height, RowHeight);
        if (!upload(row, rows[row], *cached, width, height)) return hit;
        ++uploads;
        rows[row] = {std::string{text}, width, height, frame,
                     !cached->game_font && font == Assets::LabelFontState::Loading};
        return row;
    }

    static constexpr int Unresolved = -2;
    u64 frame{};
    u32 uploads{};
    Assets::LabelFontState font{Assets::LabelFontState::Loading};
    std::array<int, MaxLabels> resolved{};
    std::array<Row, Height / RowHeight> rows{};
    std::array<Assets::LabelBitmap, 100> numbers{};
};

} // namespace VR::InFrame
