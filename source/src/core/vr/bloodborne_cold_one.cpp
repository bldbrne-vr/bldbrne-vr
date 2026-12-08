// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#include "core/vr/bloodborne_cold_one.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <optional>
#include <string>
#include <utility>
#include <vector>
#include <miniz.h>

#include "common/logging/log.h"
#include "common/singleton.h"
#include "core/file_sys/fs.h"
#include "core/vr/bloodborne_evasion.h"
#include "core/vr/body_channel.h"
#include "core/vr/bloodborne_givekit.h"
#include "core/vr/cold_one.h"
#include "core/vr/game_area.h"
#include "core/vr/tpf_patch.h"

// The Great Cold One in the world: hidden in one urn of Oedon Chapel (core/vr/cold_one.h; the
// user, 2026-11-30: "it should be hidden in one of the urns in oedon (if we break them all -
// should only show up once)").
namespace VR::Bloodborne {
namespace {

namespace Beer = VR::ColdOne;
using Bytes = std::vector<u8>;

std::optional<Bytes> Unpack(const Bytes& file) {
    const auto dcx = VR::TpfPatch::ParseDcx(file);
    if (!dcx) {
        return std::nullopt;
    }
    Bytes out(dcx->unpacked);
    mz_ulong length = dcx->unpacked;
    if (mz_uncompress(out.data(), &length, file.data() + dcx->stream, dcx->packed) != MZ_OK ||
        length != dcx->unpacked) {
        return std::nullopt;
    }
    return out;
}

// Written at the eboot's load (before the game's threads run), read by the main player's update.
bool g_urn_known = false;
Beer::Place g_urn_place{};
bool g_lamp_known = false; // (the chapel's lamp: the way the bottle rolls)
Beer::Place g_lamp_place{};
Beer::Urn g_urn; // the main player's update only
float g_floor = 0.0f; // where the sweep last met the floor under the smashed urn (above its place)

// The way the bottle rolls out: toward the lamp, the first of Beer::TumbleWays the game's
// collision finds clear of the chapel's other urns (the main player's update).
void ChooseWay() {
    auto& world = Beer::World();
    world.way_m.store(0.0f, std::memory_order_relaxed);
    if (!g_lamp_known) {
        return;
    }
    // In the world's units, as the bottle is placed (bloodborne_quickitems.cpp: urn + front * (k
    // * out_m), k world units to the metre): a hunter scaled up or down has the same way tested
    // that the bottle then takes. (Metres as units until 2026-12-07 night: right only at scale 1.)
    VR::Body::Anchor anchor{};
    const float k = VR::Body::LatestAnchor(anchor) && anchor.valid && std::isfinite(anchor.world_scale) &&
                            anchor.world_scale > 0.1f && anchor.world_scale < 10.0f
                        ? anchor.world_scale
                        : 1.0f;
    const float y = g_urn_place.y + g_floor + Beer::TumbleSweepUpM * k;
    int taken = -1;
    // (No way clear: the one that goes farthest before it meets something, that far.)
    int best = -1;
    float best_m = 0.0f;
    float x = 0.0f, z = 0.0f;
    for (int i = 0; i < static_cast<int>(Beer::TumbleWays.size()) && taken < 0; ++i) {
        const auto& way = Beer::TumbleWays[static_cast<size_t>(i)];
        if (!Beer::TumbleDirection(g_urn_place.x, g_urn_place.z, g_lamp_place.x, g_lamp_place.z,
                                   way.turn_deg, x, z)) {
            return;
        }
        const float from = Beer::TumbleSweepFromM * k,
                    to = (way.out_m + Beer::TumbleSweepPastM) * k;
        VR::Body::Vec3 normal{};
        float fraction = 0.0f;
        const MapSweep swept =
            SweepMapSphere({g_urn_place.x + x * from, y, g_urn_place.z + z * from},
                           {g_urn_place.x + x * to, y, g_urn_place.z + z * to},
                           Beer::TumbleSweepRadiusM * k, normal, fraction);
        if (swept == MapSweep::Clear) {
            taken = i;
        } else if (swept == MapSweep::Hit) {
            if (const float m = Beer::TumbleShort(way.out_m, fraction); m > best_m) {
                best = i;
                best_m = m;
            }
        }
    }
    if (taken < 0 && best < 0) {
        // (The game's collision gave no answer at all: toward you, as with no lamp.)
        LOG_INFO(Core, "VR Great Cold One: no way toward the lamp could be tested: it rolls toward "
                       "you");
        return;
    }
    const auto& way = Beer::TumbleWays[static_cast<size_t>(taken >= 0 ? taken : best)];
    const float out_m = taken >= 0 ? way.out_m : best_m;
    Beer::TumbleDirection(g_urn_place.x, g_urn_place.z, g_lamp_place.x, g_lamp_place.z,
                          way.turn_deg, x, z);
    world.way[0].store(x, std::memory_order_relaxed);
    world.way[1].store(z, std::memory_order_relaxed);
    world.way_m.store(out_m, std::memory_order_relaxed);
    LOG_INFO(Core, "VR Great Cold One: it rolls toward the lamp turned {:+.0f} deg, {:.2f} m out ({})",
             way.turn_deg, out_m,
             taken >= 0 ? "the way is clear" : "no way clear: as far as the clearest one goes");
}

void Publish(bool shown) {
    auto& world = Beer::World();
    if (shown) {
        ChooseWay();
        world.foot[0].store(g_urn_place.x, std::memory_order_relaxed);
        world.foot[1].store(g_urn_place.y + g_floor, std::memory_order_relaxed);
        world.foot[2].store(g_urn_place.z, std::memory_order_relaxed);
    }
    world.shown.store(shown, std::memory_order_release);
}

// One sweep down the middle of whatever stands at `place`.
Beer::Seen Sweep(const Beer::Place& place, float& height) {
    VR::Body::Vec3 normal{};
    float fraction = 0.0f;
    const MapSweep swept = SweepMapSphere({place.x, place.y + Beer::SweepTopM, place.z},
                                          {place.x, place.y + Beer::SweepBottomM, place.z},
                                          Beer::SweepRadiusM, normal, fraction);
    height = Beer::SweepHeight(fraction);
    return Beer::Reading(swept == MapSweep::Hit, height);
}

const char* Name(Beer::Seen seen) {
    return seen == Beer::Seen::Whole ? "whole" : seen == Beer::Seen::Smashed ? "smashed" : "nothing";
}

// TESTS (VR_COLD_ONE_URNS=1): every urn of the chapel swept as the hiding one is, each change of
// its reading logged: what the sweep makes of whole and smashed urns of both models.
struct Probe {
    std::string name;
    Beer::Place place;
    Beer::Seen seen{Beer::Seen::Nothing};
};
std::vector<Probe> g_probes;

} // Anonymous namespace

void ColdOneEbootLoaded() {
    static bool done = false;
    if (done) {
        return;
    }
    done = true;
    auto& mnt = *Common::Singleton<Core::FileSys::MntPoints>::Instance();
    std::string why;
    try {
        const auto file = mnt.ReadFile(Beer::UrnMapFile);
        const auto msb = file ? Unpack(*file) : std::nullopt;
        if (!file) {
            why = "the map file is not readable";
        } else if (!msb) {
            why = "the map file is not a DCX that unpacks";
        } else if (const auto place = Beer::FindObject(*msb, Beer::UrnObject)) {
            g_urn_place = *place;
            g_urn_known = true;
            if (const auto lamp = Beer::FindObject(*msb, Beer::LampObject)) {
                g_lamp_place = *lamp;
                g_lamp_known = true;
            }
            if (const char* all = std::getenv("VR_COLD_ONE_URNS"); all != nullptr && all[0] == '1') {
                // (tests) the chapel's other urns: both models' placements 3000 .. 3050
                for (const char16_t* model : {u"o240035_30", u"o240036_30"}) {
                    for (int n = 0; n <= 50; ++n) {
                        std::u16string name{model};
                        name.push_back(static_cast<char16_t>(u'0' + n / 10));
                        name.push_back(static_cast<char16_t>(u'0' + n % 10));
                        if (const auto at = Beer::FindObject(*msb, name)) {
                            g_probes.push_back({std::string(name.begin(), name.end()), *at});
                        }
                    }
                }
            }
        } else {
            why = "no such object in the map file (a mod's map?)";
        }
    } catch (const std::exception&) {
        why = "the map file could not be read (out of memory?)";
    }
    if (g_urn_known) {
        LOG_INFO(Core, "VR Great Cold One: its urn stands at ({:.2f}, {:.2f}, {:.2f}) in Cathedral Ward{}",
                 g_urn_place.x, g_urn_place.y, g_urn_place.z,
                 g_probes.empty() ? std::string{}
                                  : fmt::format(" (TESTS: {} urns of the chapel watched)", g_probes.size()));
    } else {
        LOG_INFO(Core, "VR Great Cold One: nowhere to be found: {}", why);
    }
}

void ColdOneTick(u8* module, u8* player) {
    {
        // Thrown (the frame counts its throws): one out of the inventory, wherever he is. The
        // game may not use an item at that moment (a menu, another use): tried for 3 s.
        static u32 thrown_seen = Beer::World().thrown.load(std::memory_order_relaxed);
        static int tries = 0;
        static s64 lose_ms = 0;
        if (const u32 thrown = Beer::World().thrown.load(std::memory_order_relaxed);
            thrown != thrown_seen) {
            thrown_seen = thrown;
            tries = 30;
        }
        if (const s64 ms = VR::GameArea::NowMs(); tries > 0 && ms >= lose_ms) {
            lose_ms = ms + 100;
            if (const char* why = ColdOneLose(module, player); why == nullptr) {
                tries = 0;
                g_urn.Lost();
            } else if (--tries == 0) {
                LOG_INFO(Core, "VR Great Cold One: thrown, but it stays in the inventory: {}", why);
            }
        }
    }
    if (!g_urn_known || VR::GameArea::Slot().load(std::memory_order_relaxed) != Beer::UrnMap) {
        if (g_urn.Shown()) {
            Publish(false);
        }
        g_urn = {}; // off the map: its urn is whole again when he is back
        return;
    }
    static s64 next_ms = 0, owned_ms = 0;
    static int owned = -1;
    const s64 now = VR::GameArea::NowMs();
    if (now < next_ms) {
        return;
    }
    next_ms = now + 100;
    std::array<float, 3> hunter{};
    const bool have = VR::GameArea::Hunter(hunter, 1000);
    const float dx = hunter[0] - g_urn_place.x, dy = hunter[1] - g_urn_place.y,
                dz = hunter[2] - g_urn_place.z;
    const bool near = have && dx * dx + dy * dy + dz * dz <= Beer::WatchM * Beer::WatchM;
    if (now >= owned_ms) {
        owned_ms = now + 1000;
        owned = ColdOneOwned(module, player);
    }
    // A hand closed on it (the frame's request): into the inventory by the game's own AddItem.
    static u32 take_seen = 0;
    if (const u32 take = Beer::World().take.load(std::memory_order_relaxed); take != take_seen) {
        take_seen = take;
        if (g_urn.Shown()) {
            if (const char* why = ColdOneTake(module, player); why == nullptr) {
                owned = 1;
                owned_ms = now + 1000;
                Beer::World().gift.fetch_add(1, std::memory_order_relaxed);
            } else {
                LOG_INFO(Core, "VR Great Cold One: a hand closed on it, not taken: {}", why);
            }
        }
    }
    float height = 0.0f;
    const Beer::Seen seen = near ? Sweep(g_urn_place, height) : Beer::Seen::Nothing;
    const bool found = g_urn.Found(), shown = g_urn.Shown();
    g_urn.Update(true, owned, seen);
    if (seen == Beer::Seen::Smashed) {
        g_floor = std::max(height - Beer::SweepRadiusM, 0.0f); // (the ball's centre to what it met)
    }
    if (g_urn.Shown() != shown) {
        Publish(g_urn.Shown());
    }
    if (g_urn.Found() != found || g_urn.Shown() != shown) {
        LOG_INFO(Core, "VR Great Cold One: its urn is {} (the sweep met something {:.2f} m up); the "
                       "bottle {}{}",
                 g_urn.Found() ? "smashed" : "whole", height,
                 g_urn.Shown() ? "shows where it stood" : "does not show",
                 owned == 1 ? " (the hunter owns it)" : owned < 0 ? " (the inventory is not known now)" : "");
    }
    if (near) {
        for (Probe& probe : g_probes) { // TESTS
            float h = 0.0f;
            const Beer::Seen now_seen = Sweep(probe.place, h);
            if (now_seen != probe.seen) {
                LOG_INFO(Core, "VR Great Cold One: TESTS urn {} at ({:.2f}, {:.2f}, {:.2f}): {} -> {} "
                               "({:.2f} m up)",
                         probe.name, probe.place.x, probe.place.y, probe.place.z, Name(probe.seen),
                         Name(now_seen), h);
                probe.seen = now_seen;
            }
        }
    }
}

} // namespace VR::Bloodborne
