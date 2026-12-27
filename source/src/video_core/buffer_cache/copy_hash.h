// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <cstdint>
#include <xxhash.h>

namespace VideoCore {

namespace Detail {
std::uint64_t CopyHash240(const void* data) noexcept;
} // namespace Detail

// Keep the ordinary XXH3 result for every length, including the verification read.
inline std::uint64_t CopyHash(const void* data, std::uint32_t size) noexcept {
    return size == 240 ? Detail::CopyHash240(data) : XXH3_64bits(data, size);
}

} // namespace VideoCore
