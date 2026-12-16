// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.

#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include "common/types.h"
#include "core/vr/thumb_layout.h"
#include "core/vr/vr_page_render.h"

// The VR settings page at runtime (vr.ini vr_menu=1): opened by A on the Options grid's VR tile
// (core/vr/bloodborne_vrtile.cpp), owned by the OpenXR presenter while it is up (it gets the
// controllers, the game gets a neutral pad), drawn on a worker thread (vr_page_render.h) and shown
// on its own layer at the menu canvas (renderer_vulkan/vr_page_layer.h). Values: the live settings
// (applied at once) and vr.ini (VR::SaveSetting / RemoveSetting, the safe writer).
namespace VR::Page {

// The death choice's input (Runtime::HandleInput): only on a view already shown (`shown_now`: the
// newest drawn view is on screen). Back (Last lantern, which ends the soft save) once the page has
// been seen at all (`shown_ever`): a dodge mashed as the hunter dies is no choice. It still escapes
// a page left unseen DeathBackStallNs after its offer (a stalled redraw), as the lamp page's back.
inline constexpr s64 DeathBackStallNs = 2'000'000'000;
constexpr bool DeathInputTaken(bool back, bool shown_now, bool shown_ever, s64 since_offer_ns) {
    return back ? shown_ever || since_offer_ns >= DeathBackStallNs : shown_now;
}

// One input frame of the page (frame thread): presses as edges, the D-pad with its repeat.
struct Input {
    bool up{false}, down{false}, left{false}, right{false}; // a step (first press or a repeat)
    bool confirm{false};                                    // A (or X)
    bool back{false};                                       // B (or Y)
    bool tab_prev{false};                                   // the left grip
    bool tab_next{false};                                   // the right grip
    // The triggers: the highlighted row's previous / next value, as the stick pushed left / right
    // (the press, then held a repeat at the stick's pace; the pointing trigger only while its ray
    // is not on the page).
    bool value_prev{false}; // the left trigger
    bool value_next{false}; // the right trigger
    // The right controller's ray on the page (stage px of the page), and its trigger.
    bool ray_on_page{false};
    float ray_x{0.0f};
    float ray_y{0.0f};
    bool trigger_pressed{false}; // the right trigger's press edge with the ray on the page
    bool trigger_held{false};
    bool trigger_released{false};
    // The pointing trigger on the page but on nothing that reacts (the panel, the help line):
    // the value step it is then (+1: the right trigger's next value).
    int trigger_step{1};
    // Show VR controls (core/vr/controls_view.h): the controllers in your hands this frame,
    // physical (Quest Touch names, as bound, before any stick swap): pressed, squeezed or pushed,
    // and touched (the capacitive sensors), and the hands' speeds (m/s). `live`: filled.
    bool live{false};
    std::array<bool, Thumbs::ControlCount> held{};
    std::array<bool, Thumbs::ControlCount> touched{};
    float right_speed{0.0f};
    float left_speed{0.0f};
    float dt{0.0f}; // seconds since the last input frame
    // The gamepad (a gamepad play style's controls view): its own buttons held (PagePad::Bit),
    // its sticks pushed past half way, and its back press (Circle) this frame.
    std::uint32_t pad_held{0};
    bool pad_stick_l{false};
    bool pad_stick_r{false};
    bool pad_back{false};
};

enum class Event : unsigned char {
    None,
    Closed,      // B on the page: back to the Options grid
    CloseAll,    // (Menu): the page closed, the presenter presses Options to close the grid too
    Clicked,     // a pointer click acted (a tick on the right controller)
};

class Runtime {
public:
    static Runtime& Get();

    // The VR tile's handler (the game's menu thread): one request per A press.
    void RequestOpen();
    // Any thread: seconds since the last RequestOpen (huge when none yet). The game draws 1-4
    // frames of its menu without the menu right after the A; the UI layer holds them.
    [[nodiscard]] double SecondsSinceRequest() const;
    // Frame thread. True once per opening, including a replacement on the same frame.
    // A failed layer still needs to answer native offers so the game can continue.
    bool PollOpen(bool layer_failed = false);
    // Any thread (the game's pad reads keep the gamepad from the game while it is open).
    [[nodiscard]] bool IsOpen() const;
    // The page's layer is up (open, or fading out after a close).
    [[nodiscard]] bool Visible() const;
    // Only a modal page dims the underlying menu and holds its placement.
    [[nodiscard]] bool CoversMenu() const;
    // Frame thread: this page pauses game frames; present it independently through fade-out.
    [[nodiscard]] bool RequiresLivePresentation() const;
    void Close(const char* why);
    // Frame thread: the page's input (only while open). Returns what the presenter must do.
    Event HandleInput(const Input& in);
    // Frame thread: fades and the cursor pulse. `dt` seconds.
    void Tick(float dt);
    // 0..1: the page layer's opacity (the game's page fade-in / fade-out, 0.2 s).
    [[nodiscard]] float Opacity() const;
    // The co-op countdown (coop_down.h): drawn small and below the sightline, so a downed player
    // still watches the fight (the full page was 67 x 46 deg). Kept through its fade-out.
    [[nodiscard]] bool Compact() const;
    // The page's slide while it fades in (stage px down; 0 in VR: it appears in place).
    [[nodiscard]] float SlideStagePx() const;
    // The selection glow's pulse (the game's cursor: 1 -> 0.4 -> 1 over a second).
    [[nodiscard]] float GlowPulse() const;
    // The controller's own names for the buttons (the presenter, from the interaction profile).
    void SetGlyphs(const Glyphs& glyphs);
    // The interaction profile bound for the controllers in your hands (and whether its trackpad
    // d-pad map was taken): the controls view draws that family and its buttons. `system`: the
    // headset's XrSystemProperties::systemName (a PS VR2's Touch profile is its Sense controllers).
    void SetController(const std::string& profile, bool dpad, std::string_view system = {});
    // Show VR controls is up (over the page; B returns to the page).
    [[nodiscard]] bool ControlsOpen() const;
    // A newer finished image than `serial` (the presenter uploads it).
    bool TakeImage(u64& serial, std::shared_ptr<const Image>& page,
                   std::shared_ptr<const Image>& glow, u64& lamp_revision);
    // Frame thread: revision of the visible page in an accepted XR submission, or zero if absent.
    void ImagePresented(u64 lamp_revision);
    // The game's grid closed under the page (or the game left the menu): the page goes too.
    void GameMenuClosed();
    // A help line until the next move or change.
    void SetNotice(const std::string& text);

    struct Stats {
        u32 opens{0};
        u32 closes{0};
        u32 renders{0};
        u32 changes{0};
        double render_ms_max{0.0};
        double render_ms_sum{0.0};
        u32 controls_opens{0};   // Show VR controls
        u32 controls_renders{0};
    };
    Stats GetStats() const;

private:
    Runtime();
    ~Runtime();
    struct Impl;
    std::unique_ptr<Impl> impl;
};

} // namespace VR::Page
