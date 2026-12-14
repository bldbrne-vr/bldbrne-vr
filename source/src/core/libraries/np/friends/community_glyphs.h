// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace Libraries::Np::Friends::Glyphs {

// The game's actual EquipParamGoods table (including mods) is available at boot.
// Never call a guest lookup function from a service thread. Missing rows can
// crash both the altar and subsequent loads of the resulting character.
inline std::array<std::atomic_bool, 800> chalices{};

inline void RegisterGoods(int id) {
    if (id >= 6100 && id < 6900) {
        chalices[id - 6100].store(true, std::memory_order_relaxed);
    }
}

inline bool HasGoods(std::uint32_t id) {
    return id >= 6100 && id < 6900 && chalices[id - 6100].load(std::memory_order_relaxed);
}

// An in-memory compatibility row is not proof that other edited glyphs
// referencing the same cut chalice are usable.
inline std::atomic_bool echo_chalice_ready{false};

inline bool Available(std::string_view word, std::uint32_t goods) {
    return HasGoods(goods) || (goods == 6809 && word == "cummmfpk" &&
                               echo_chalice_ready.load(std::memory_order_relaxed));
}

inline bool ValidWord(std::string_view word) {
    return word.size() == 8 &&
           word.find_first_not_of("abcdefghijkmnpqrstuvwxyz23456789") == std::string_view::npos;
}

// The source mixes single-digit and zero-padded hex.
inline bool DecodeByte(std::string_view hex, std::uint8_t& value) {
    if (hex.size() < 3 || hex.size() > 4 || !hex.starts_with("0x")) {
        return false;
    }
    const auto end = hex.data() + hex.size();
    const auto parsed = std::from_chars(hex.data() + 2, end, value, 16);
    return parsed.ec == std::errc{} && parsed.ptr == end;
}

struct Layout {
    std::array<std::uint8_t, 124> form{};
    std::uint32_t goods{};
};

// Altar slot layout documented in visy/bloodborne_pc_windows_port, docs/party/chalice.md
// section 13. The save uses big-endian words. The game's network reader wants a
// little-endian v4 header, map, goods and nine layout pairs. Omit the source
// channel ID and leave the creator name and reserved tail zeroed.
inline std::optional<Layout> Convert(std::span<const std::uint8_t> record) {
    Layout out;
    if (record.size() != out.form.size() || record[12] != 0x1d ||
        !std::equal(record.begin(), record.begin() + 4, record.begin() + 12)) {
        return std::nullopt;
    }
    out.form[0] = 4;
    out.form[4] = 124;
    for (std::size_t i = 12; i < 92; i += 4) {
        std::reverse_copy(record.data() + i, record.data() + i + 4, out.form.data() + (i - 4));
    }
    out.goods = (std::uint32_t{record[16]} << 24) | (std::uint32_t{record[17]} << 16) |
                (std::uint32_t{record[18]} << 8) | record[19];
    if (out.goods < 6100 || out.goods >= 6900) {
        return std::nullopt;
    }
    return out;
}

} // namespace Libraries::Np::Friends::Glyphs
