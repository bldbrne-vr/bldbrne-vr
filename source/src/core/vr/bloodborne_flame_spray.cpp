// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#include "core/vr/bloodborne_flame_spray.h"

#include <chrono>
#include <cstdlib>
#include <exception>

#include "common/logging/log.h"
#include "common/singleton.h"
#include "core/file_sys/file_override.h"
#include "core/file_sys/fs.h"
#include "core/vr/enemy_flames.h"
#include "core/vr/flame_light.h"
#include "core/vr/flame_spray_codec.h"
#include "core/vr/vr_session.h"

namespace VR::Bloodborne {
namespace {

using FlameSpray::Bytes;

// (VR_ENEMY_FLAMES=0, tests: the game's light in every flame.)
bool EnemyLightsWanted() {
    const char* const env = std::getenv("VR_ENEMY_FLAMES");
    return env == nullptr || env[0] != '0';
}

} // Anonymous namespace

void PrepareFlameEffects(bool can_send) {
    // (VR_FLAME_SPRAY=0, tests: the game's own look.)
    if (const char* env = std::getenv("VR_FLAME_SPRAY"); env != nullptr && env[0] == '0') {
        return;
    }
    // (Without our bullets, in parameters another mod changed, or the game's calls that send them,
    // the gun would be left with next to no fire.)
    if (!FlameSpray::row_pack.Planned() || !can_send) {
        LOG_WARNING(Core, "VR flame spray: no flames of ours can be sent; the game's own flame");
        return;
    }
    // (The game's lights go only where ours take their place: with our graphics, drawn by the
    // composite that `fog_light` brings; the enemies' flames are counted at their launch.)
    const bool lights = VR::GraphicsOn() && VR::GetSettings().fog_light;
    FlameSpray::Serve serve{lights, lights && VR::IsEnabled() && EnemyLightsWanted()};
    try {
        auto file = Common::Singleton<Core::FileSys::MntPoints>::Instance()->ReadFile(
            FlameSpray::EffectsPath);
        if (!file) {
            LOG_WARNING(Core,
                        "VR flame spray: no effect archive; the Flamesprayer keeps its own flame");
            return;
        }
        // (An exception in the worker, out of memory, leaves the game's own file: file_override.h.)
        Core::FileSys::SetFileOverrideDeferred(
            FlameSpray::EffectsPath,
            [file = std::move(*file), serve]() mutable {
                const auto started = std::chrono::steady_clock::now();
                const std::size_t before = file.size();
                Bytes made = FlameSpray::Build(file, serve);
                Bytes{}.swap(file);
                if (!made.empty() && !FlameSpray::row_pack.Packed()) {
                    LOG_WARNING(Core,
                                "VR flame spray: parameter packing failed; keeping the game's flame");
                    return Bytes{};
                }
                FlameSpray::effects_ready.store(!made.empty(), std::memory_order_release);
                FlameLight::ours.store(serve.our_light && !made.empty(), std::memory_order_release);
                EnemyFlames::ours.store(serve.enemy_light && !made.empty(),
                                        std::memory_order_release);
                LOG_INFO(Core, "VR flame spray: {} ({:.1f} -> {:.1f} MB, {:.0f} ms on the worker)",
                         made.empty() ? "the effect archive is not one it understands: the "
                                        "Flamesprayer keeps its own flame"
                                      : "the Flamesprayer flies the enemies' flame",
                         static_cast<double>(before) * 1e-6, static_cast<double>(made.size()) * 1e-6,
                         std::chrono::duration<double, std::milli>(
                             std::chrono::steady_clock::now() - started)
                             .count());
                return made;
            },
            "VR flame spray");
    } catch (const std::exception& e) {
        LOG_WARNING(Core, "VR flame spray: not prepared ({}); the game's own flame", e.what());
    }
}

} // namespace VR::Bloodborne
