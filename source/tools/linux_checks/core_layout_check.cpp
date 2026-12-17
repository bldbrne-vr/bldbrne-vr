// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
// Which cores the game's threads get (platform/linux/core_layout.h).
#include <cstdlib>
#include "check.h"
#include "platform/linux/core_layout.h"
int main() {
    using Groups = std::vector<std::vector<std::vector<int>>>;
    Linux::CoreLayout l;
    // A 3900X: four groups of three cores.
    Groups g;
    for (int a = 0; a < 4; ++a) {
        g.emplace_back();
        for (int c = 0; c < 3; ++c) g.back().push_back({a * 3 + c, a * 3 + c + 12});
    }
    CHECK(Linux::MakeCoreLayout(g, l));
    for (int c = 0; c < 3; ++c) {
        CHECK(CPU_COUNT(&l.render[c]) == 2 && CPU_ISSET(c, &l.render[c]) && CPU_ISSET(c + 12, &l.render[c]));
        CHECK(!CPU_ISSET(c, &l.rest) && !CPU_ISSET(c + 12, &l.rest));
    }
    CHECK(CPU_COUNT(&l.rest) == 18 && CPU_COUNT(&l.main) == 6 && CPU_ISSET(3, &l.main));
    CHECK(!Linux::MakeCoreLayout({g[0], g[1]}, l));                   // 5900X, 5950X: two groups
    CHECK(!Linux::MakeCoreLayout({g[0]}, l));                         // one cache for all
    CHECK(!Linux::MakeCoreLayout({{{0}, {1}}, {{2}, {3}}, {{4}, {5}}}, l)); // two cores a group
    CHECK(!Linux::MakeCoreLayout({}, l));
    // This computer: the main thread leaves the reserved group, a thread it starts does too.
    // The layout is opt-in (BBVR_RENDER_L3=1); turned on here before its first use.
    setenv("BBVR_RENDER_L3", "1", 1);
    unsetenv("VR_ANY_CORE");
    if (Linux::MakeCoreLayout(Linux::ReadCoreGroups(), l)) {
        cpu_set_t now;
        Linux::PlaceThisThread("anything");
        sched_getaffinity(0, sizeof(now), &now);
        CHECK(CPU_EQUAL(&now, &l.rest));
        Linux::PlaceThisThread("fast:StageB");
        sched_getaffinity(0, sizeof(now), &now);
        CHECK(CPU_EQUAL(&now, &l.render[0]));
        Linux::PlaceThisThread("shadPS4:GpuCommandProcessor"); // the thread's whole name
        sched_getaffinity(0, sizeof(now), &now);
        CHECK(CPU_EQUAL(&now, &l.render[1]));
    }
    return Finish("core layout");
}
