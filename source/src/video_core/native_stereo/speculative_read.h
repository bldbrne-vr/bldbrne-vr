// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.
// Windows prerequisite for speculative resource-table reads.
#pragma once
#ifdef _WIN32
#include <windows.h>
namespace ScratchDraw {
inline thread_local bool speculative_read_active{};
// Called before normal renderer fault dispatch. Only data-read access violations
// inside the narrow guard bypass it; writes and instruction faults remain errors.
inline bool IsSpeculativeReadFault(EXCEPTION_POINTERS* fault) {
    return speculative_read_active && fault && fault->ExceptionRecord &&
           fault->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION &&
           fault->ExceptionRecord->NumberParameters >= 2 &&
           fault->ExceptionRecord->ExceptionInformation[0] == 0;
}
// The callback may only perform raw reads/copies. Do allocations and construct
// C++ owners outside this SEH boundary so a read fault cannot skip their teardown.
__declspec(noinline) inline bool TrySpeculativeRead(void (*read)(void*), void* context) {
    const bool previous = speculative_read_active;
    bool success = false;
    speculative_read_active = true;
    __try {
        __try {
            read(context);
            success = true;
        } __except (IsSpeculativeReadFault(GetExceptionInformation())
                        ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        }
    } __finally {
        speculative_read_active = previous;
    }
    return success;
}
}
#elif defined(__linux__) && defined(__x86_64__)
#include "platform/linux/speculative_read.h"
#endif
