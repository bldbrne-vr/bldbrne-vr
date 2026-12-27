// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#include "video_core/buffer_cache/copy_hash.h"

// Allow constant propagation through xxHash's normally noinline 129 to 240 byte
// routine. Keep the header-only configuration local to this translation unit.
#define XXH_INLINE_ALL
#define XXH_NO_INLINE_HINTS 1
#include <xxhash.h>

namespace VideoCore::Detail {

std::uint64_t CopyHash240(const void* data) noexcept {
    return XXH3_64bits(data, 240);
}

} // namespace VideoCore::Detail
