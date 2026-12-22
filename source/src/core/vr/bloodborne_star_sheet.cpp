// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#include "core/vr/bloodborne_star_sheet.h"

#include <array>
#include <cstdlib>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <utility>

#include "common/logging/log.h"
#include "common/singleton.h"
#include "core/file_sys/file_override.h"
#include "core/file_sys/fs.h"
#include "core/vr/eye_cant.h"
#include "core/vr/render_tilt.h"
#include "core/vr/star_sheet_codec.h"
#include "core/vr/vr_session.h"

namespace VR::Bloodborne {
namespace {
using namespace VR::StarSheet;

// The layers' names in the overrides' log, one for each of Sheets.
constexpr std::array<const char*, Sheets.size()> Tags{"Living Failures night sky",
                                                      "Wet Nurse darkness"};

std::mutex g_mutex;
// The fit each sheet's archive layer was last asked to be built with (under g_mutex).
std::array<std::optional<Fit>, Sheets.size()> g_fit;

// What the settings let the picture show past the eyes' own angles, and how far below the head
// the render camera may look. Both only with the late warp (vr.ini late_warp; the launcher's
// native preset runs without it): it turns the finished picture to the head, so a head turn shows
// the render's margin (fov_margin_deg, as the camera sizes it: core/vr/render_tilt.h), and it is
// what the render pitch bias needs. The settings, not the moment's state: the file is made at a
// load and has to hold while you play.
struct Shown {
    float beyond, bias;
};
Shown ShownBySettings() {
    const auto& s = VR::GetSettings();
    if (s.late_warp == 0) {
        return {0.0f, 0.0f};
    }
    const float bias = s.render_pitch_bias_deg * Deg;
    return {Tilt::MarginDeg(s.fov_margin_deg, s.render_pitch_min_margin_deg, bias) * Deg, bias};
}

// `sheet` sized for the headset as it is now: each eye's view seen from the head (a canted eye's
// cover) and where the eye sits. The eyes as last tracked: a headset put down during the load
// still has them. Nothing before the runtime first located them.
std::optional<Fit> HeadFit(const Sheet& sheet) {
    const HeadState head = VR::GetLastTrackedHead();
    if (!head.valid) {
        return {};
    }
    std::array<Eye, 2> eyes{};
    for (std::size_t i = 0; i < eyes.size(); ++i) {
        const Fov fov = Cant::Cover(head.eye_fov[i], head.eye_pose[i].orientation);
        eyes[i] = Eye{fov.angle_left, fov.angle_right, fov.angle_up, fov.angle_down,
                      head.eye_pose[i].position.x};
    }
    const Shown shown = ShownBySettings();
    return FitFor(sheet, eyes, shown.beyond, shown.bias);
}

// The layer's file: `sheet`'s archive under it with the sheet sized to `fit`. An exception: not
// built, the game's own archive is served (logged by the layer).
Bytes LayerFile(const Sheet& sheet, const Fit fit) {
    auto& mounts = *Common::Singleton<Core::FileSys::MntPoints>::Instance();
    std::optional<Bytes> file;
    {
        const Core::FileSys::FileOverrideLayerBypass under;
        file = mounts.ReadFile(sheet.archive);
    }
    if (!file) {
        throw std::runtime_error("not readable");
    }
    Bytes fixed = Build(*file, sheet, fit);
    if (fixed.empty()) {
        throw std::runtime_error("not the retail archive or effect");
    }
    LOG_INFO(Core,
             "VR night sky: {} sized to the headset's view: {:.2f} x {:.2f}, its middle {:+.2f} "
             "from the camera's axis (the game's: {:.1f} x {:.1f}, {:+.1f}), {:.0f} ahead",
             sheet.what, fit.width, fit.height, fit.centre, sheet.width, sheet.height, sheet.centre,
             sheet.distance);
    return fixed;
}

// Asked at each open of Sheets[I]'s archive (any thread, outside the overrides' lock): the sheet
// is sized for the headset as it is at that moment, so the file is built when the area loads, and
// built again for a later load if the headset's view changed meanwhile (should it change while a
// build runs, that load may still get the earlier view's file; the next one is right). Before
// the eyes were ever located the game's own archive is served. (One function for each sheet: the
// layer's switch is a plain function.)
template <std::size_t I>
bool LayerOn() {
    const Sheet& sheet = Sheets[I];
    const auto now = HeadFit(sheet);
    std::scoped_lock lk{g_mutex};
    std::optional<Fit>& fit = g_fit[I];
    if (now && fit && !(*now == *fit)) {
        // Another view than the built file's: the layer anew (its file is dropped).
        Core::FileSys::SetFileOverrideLayer(sheet.archive, LayerOn<I>, nullptr, Tags[I]);
    }
    if (now) {
        fit = now;
    }
    if (!fit) {
        static bool logged = false;
        if (!logged) {
            logged = true;
            LOG_INFO(Core,
                     "VR night sky: the headset's eyes are not known yet at this load: the "
                     "game's own {} until the area loads again",
                     sheet.what);
        }
        return false;
    }
    // (Nothing happens when it is already built, queued or being built.)
    Core::FileSys::QueueFileOverrideLayer(
        sheet.archive, [&sheet, built = *fit] { return LayerFile(sheet, built); });
    return true;
}

template <std::size_t... I>
void SetLayers(std::index_sequence<I...>) {
    (Core::FileSys::SetFileOverrideLayer(Sheets[I].archive, LayerOn<I>, nullptr, Tags[I]), ...);
}

} // namespace

void StarSheetEbootLoaded() {
    // Diagnostic escape hatch, not a setting: VR_STAR_SHEET_FIX=0 leaves the game's own sheets
    // (every one of Sheets).
    const char* const enabled = std::getenv("VR_STAR_SHEET_FIX");
    if (enabled != nullptr && enabled[0] == '0') {
        return;
    }
    SetLayers(std::make_index_sequence<Sheets.size()>{});
}
} // namespace VR::Bloodborne
