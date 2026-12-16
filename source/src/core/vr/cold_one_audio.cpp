// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#include <cmrc/cmrc.hpp>
#include "core/vr/cold_one_audio.h"

CMRC_DECLARE(res);

namespace VR::ColdOne {
std::span<const char> SipBank() {
    constexpr auto path = "src/resources/vr/cold_one_sips.pcm";
    const auto fs = cmrc::res::get_filesystem();
    if (!fs.is_file(path))
        return {};
    const auto file = fs.open(path);
    return {file.begin(), file.size()};
}
} // namespace VR::ColdOne
