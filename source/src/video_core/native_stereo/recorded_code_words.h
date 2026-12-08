// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.
// Own each instruction word before decoding it; peeks and later reads see one value.
#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>
namespace ScratchDraw {
inline std::uint32_t ReadRecordedWord(const std::uint32_t* source, std::size_t index,
                                     std::vector<std::uint32_t>& words) {
    while (words.size() <= index) words.push_back(source[words.size()]);
    return words[index];
}
} // namespace ScratchDraw
