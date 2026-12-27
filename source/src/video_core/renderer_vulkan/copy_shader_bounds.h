// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <cstdint>
#include <limits>

namespace Vulkan::CopyShaderBounds {

// The tracker covers 40-bit guest addresses and a copy batch uses 32-bit byte
// offsets and sizes. Prove both limits once before multiplying record indices.
constexpr bool ValidBuffer(std::uint64_t base, std::uint32_t stride, std::uint32_t records) {
    constexpr auto limit = std::uint64_t{1} << 40;
    const auto bytes = std::uint64_t{stride} * records;
    return base != 0 && base < limit && bytes != 0 &&
           bytes <= std::numeric_limits<std::uint32_t>::max() && bytes <= limit - base;
}

// Image-copy descriptors with zero stride count bytes (AmdGpu::Buffer::GetSize).
// Validate before narrowing the product or looking up an image in the texture cache.
constexpr bool ValidImageBuffer(std::uint64_t base, std::uint32_t stride, std::uint32_t records) {
    return ValidBuffer(base, stride == 0 ? 1 : stride, records);
}

// A write in one batch can feed a later batch. Check the entire dispatch before
// filtering. ValidBuffer and Fits already bounded the ranges to guest memory.
constexpr bool MayAlias(std::uint64_t src_begin, std::uint64_t src_end,
                        std::uint64_t dst_base, std::uint64_t dst_bytes, const auto& copies) {
    if (dst_base >= src_end || dst_base + dst_bytes <= src_begin) {
        return false;
    }
    // Broad descriptors can share an arena. Only inspect the actual writes in
    // this case. A write into a gap between reads conservatively keeps all copies.
    for (const auto& copy : copies) {
        const auto begin = dst_base + copy.dstOffset;
        if (begin < src_end && begin + copy.size > src_begin) {
            return true;
        }
    }
    return false;
}

struct Control {
    std::uint32_t dst_idx, src_idx, end;

    // end is inclusive. Widen before adding, including for an end of UINT32_MAX.
    constexpr bool Fits(std::uint32_t src_records, std::uint32_t dst_records) const {
        return std::uint64_t{src_idx} + end < src_records &&
               std::uint64_t{dst_idx} + end < dst_records;
    }
};
static_assert(sizeof(Control) == 12);

constexpr bool ValidControls(std::uint64_t base, std::uint32_t stride, std::uint32_t records,
                             std::uint32_t count) {
    // Bound temporary storage to the portable one-dimensional dispatch limit.
    return stride == sizeof(Control) && count <= 65535 && count <= records &&
           ValidBuffer(base, stride, count);
}

} // namespace Vulkan::CopyShaderBounds
