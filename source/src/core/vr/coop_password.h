// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <array>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>

namespace VR::CoopPassword {

// GameDataMan's options hold eight UTF-16 characters and a terminator.
// Only retain copies. The game can replace its options during a load.
using Field = std::array<char16_t, 9>;

constexpr bool Supported(char16_t c) {
    return (c >= u'a' && c <= u'z') || (c >= u'A' && c <= u'Z') ||
           (c >= u'0' && c <= u'9') || c == u'-' || c == u' ';
}

inline std::optional<Field> Encode(std::string_view value) {
    Field field{};
    if (value.size() >= field.size())
        return std::nullopt;
    for (size_t i = 0; i < value.size(); ++i) {
        if (!Supported(static_cast<unsigned char>(value[i])))
            return std::nullopt;
        field[i] = value[i];
    }
    return field;
}

inline std::optional<std::string> Decode(const Field& field) {
    std::string value;
    for (auto ch : field) {
        if (!ch)
            return value;
        if (!Supported(ch))
            return std::nullopt;
        value.push_back(static_cast<char>(ch));
    }
    return std::nullopt;
}

inline void Mirror(void* destination, const std::optional<std::string>& saved) {
    if (!saved)
        return; // No configured password or Friends disabled. Leave vanilla settings alone.
    // A long phrase belongs to Friends only. Never join a different group by truncating it.
    const Field field = Encode(*saved).value_or(Field{});
    if (std::memcmp(destination, field.data(), sizeof(field)) != 0)
        std::memcpy(destination, field.data(), sizeof(field));
}

struct Menu {
    Field shown{};
    bool open{};

    void Begin(const void* source) {
        std::memcpy(shown.data(), source, sizeof(shown));
        open = true;
    }

    // Applying brightness, audio, etc. also copies the whole options block.
    // An unchanged menu must never undo a newer VR edit or import an old vanilla code.
    std::optional<std::string> Changed(const void* source) {
        if (!open)
            return std::nullopt;
        Field field{};
        std::memcpy(field.data(), source, sizeof(field));
        const auto value = Decode(field);
        const bool changed = value && value != Decode(shown);
        shown = field;
        return changed ? value : std::nullopt;
    }
};

} // namespace VR::CoopPassword
