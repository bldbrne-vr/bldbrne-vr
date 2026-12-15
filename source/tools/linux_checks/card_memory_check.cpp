// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
// card_memory_check [tier]: the graphics memory the defaults go by (0 base, 1 ten, 2 twelve, 3 sixteen GB).
#include <cstdio>
#include <cstdlib>
#include "core/vr/card_memory.h"
#include "core/vr/card_tier.h"
int main(int argc, char** argv) {
    const u64 bytes = VR::CardMemoryBytes();
    const auto tier = VR::CardTier::Of(bytes);
    std::printf("%llu tier %d\n", static_cast<unsigned long long>(bytes), static_cast<int>(tier));
    return argc > 1 ? static_cast<int>(tier) != std::atoi(argv[1]) : bytes == 0;
}
