// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once
#include <cstdio>
inline int g_failed = 0;
#define CHECK(condition)                                                                           \
    do {                                                                                           \
        if (!(condition)) {                                                                        \
            std::printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #condition);                     \
            ++g_failed;                                                                            \
        }                                                                                          \
    } while (false)
inline int Finish(const char* name) {
    std::printf("%s: %s\n", name, g_failed ? "FAILED" : "ok");
    return g_failed != 0;
}
