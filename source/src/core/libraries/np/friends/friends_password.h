// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <random>
#include <string>

namespace Libraries::Np::Friends {

// The native menu has eight slots. 36^8 possible groups, comparable to the
// previous four words and four digits. All characters exist on both keyboards.
inline std::string MakePassword() {
    static constexpr char alphabet[] = "abcdefghijklmnopqrstuvwxyz0123456789";
    std::random_device rd;
    std::uniform_int_distribution<unsigned> pick(0, sizeof(alphabet) - 2);
    std::string result(8, ' ');
    for (auto& ch : result)
        ch = alphabet[pick(rd)];
    return result;
}

} // namespace Libraries::Np::Friends
