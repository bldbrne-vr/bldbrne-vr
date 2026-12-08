// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.
// Allocation-free raw discovery. Call only inside a speculative read boundary.
#pragma once
#include "video_core/amdgpu/regs_shader.h"
#include <cstring>
#include <limits>
namespace ScratchDraw {
inline bool ReadShaderHeaderUnsafe(uintptr_t code, AmdGpu::BinaryInfo& output) {
    if (!code || code > std::numeric_limits<uintptr_t>::max() - 0x10000 - sizeof(output)) return false;
    uint32_t prefix[2];
    std::memcpy(prefix, reinterpret_cast<const void*>(code), sizeof(prefix));
    if (prefix[0] == 0xBEEB03FF) {
        const uint64_t offset = (uint64_t(prefix[1]) + 1) * 8;
        if (offset <= std::numeric_limits<uintptr_t>::max() - code - sizeof(output)) {
            std::memcpy(&output, reinterpret_cast<const void*>(code + offset), sizeof(output));
            if (output.Valid()) return output.length >= 4 && output.length % 4 == 0;
        }
    }
    for (size_t i = 0; i < 0x4000; ++i) {
        std::memcpy(&output, reinterpret_cast<const void*>(code + i * 4), sizeof(output));
        if (output.Valid()) return output.length >= 4 && output.length % 4 == 0;
    }
    return false;
}
}
