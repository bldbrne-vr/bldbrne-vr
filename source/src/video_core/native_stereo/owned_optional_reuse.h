// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.
#pragma once
#include <optional>
#include <utility>
namespace ScratchOwned {
// The return value owns its data; no reference to source or spare escapes.
template<class T>
std::optional<T> CopyForReturn(const std::optional<T>& source, std::optional<T>* spare) {
    if (!source) return std::nullopt;
    if (!spare) return source;
    *spare = source;
    return std::move(*spare);
}
}
