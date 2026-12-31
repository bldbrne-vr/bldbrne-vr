// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <string>
#include <fmt/format.h>
#include "common/thread.h"

namespace Common::WindowsStartup {
inline std::string PowerText(ProcessPowerResult request) {
    if (request.timers) return "speed+timer";
    if (request.speed) return fmt::format("speed-only(combined-error={})", request.combined_error);
    return fmt::format("failed(combined-error={},speed-error={})", request.combined_error,
                       request.speed_error);
}

// The highest efficiency class is fastest. Some CPUs expose more than two classes.
struct Cores {
    unsigned total{}, fastest{};
    u8 highest{};

    void Add(u8 level) {
        ++total;
        if (level > highest) {
            highest = level;
            fastest = 0;
        }
        if (level == highest) ++fastest;
    }

    std::string Text() const {
        if (!total) return "unknown";
        if (total == fastest) return fmt::format("{}(one-class)", total);
        return fmt::format("{}fast+{}other", fastest, total - fastest);
    }
};

// A successful hint means the OS accepted the request, not that affinity is pinned.
struct Hint {
    enum Kind : u32 {
        Unseen, None, Disabled, QueryFailed, Accepted, Rejected, L3, L3Skipped
    } kind{};
    u32 value{};

    std::string Text() const {
        switch (kind) {
        case Disabled: return "disabled";
        case QueryFailed: return fmt::format("query-error({})", value);
        case Accepted: return fmt::format("accepted({})", value);
        case Rejected: return fmt::format("error({})", value);
        case L3: return fmt::format("L3(id={})", value);
        case L3Skipped: return "L3-skipped";
        case None: return "none";
        default: return "-";
        }
    }
};
} // namespace Common::WindowsStartup
