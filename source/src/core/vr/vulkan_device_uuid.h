// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <string>

namespace VR {
inline std::string VulkanDeviceUuid(const std::uint8_t (&bytes)[16]) {
    if (std::none_of(std::begin(bytes), std::end(bytes), [](auto b) { return b != 0; }))
        return {};
    constexpr char hex[] = "0123456789abcdef";
    std::string result;
    result.reserve(32);
    for (const auto byte : bytes) {
        result.push_back(hex[byte >> 4]);
        result.push_back(hex[byte & 15]);
    }
    return result;
}
} // namespace VR
