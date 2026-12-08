// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
// LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
// changes under the same licence, and release any model trained on this file as it requires.
// Shared by the Windows and Linux ImGui launchers.
    void ExtrasTab() {
        if (Finds(nullptr, "free camera fly flying sightseeing photo photo mode explore spectator"))
            Row("Free camera", "Sightseeing in VR from the start of the next launch.",
                LeftHandedNow() // left-handed play: the controllers trade jobs
                    ? "Right stick: fly. Left stick: turn / height. The trigger, a grip or the right "
                      "stick pressed: fast (two at once: faster). A: the view back to the hunter. B: "
                      "free camera off. Menu: game menu. In the game: VR page > You > Free camera. "
                      "Enemies ignore the hunter while it is on; distant areas may not load. The "
                      "world does not pause."
                    : "Left stick: fly. Right stick: turn / height. The trigger, a grip or the left "
                      "stick pressed: fast (two at once: faster). X: the view back to the hunter. Y: "
                      "free camera off. Menu: game menu. In the game: VR page > You > Free camera. "
                      "Enemies ignore the hunter while it is on; distant areas may not load. The "
                      "world does not pause.", [&] {
                    bool enabled = profile.free_camera;
                    if (Checkbox("Free camera next launch", &enabled)) Try([&] {
                        RequireStopped();
                        auto updated = profile;
                        updated.free_camera = enabled;
                        SaveUiProfile(updated);
                        profile = std::move(updated);
                        status = enabled ? "Free camera on from the start of the next launch."
                                         : "Normal camera on the next launch.";
                    });
                });
        if (Finds(nullptr, "non-aggro non aggro mode enemies ignore me stealth peaceful passive "
                           "explore"))
            Row("Non-aggro mode", "Enemies ignore you until you attack. Applies next launch.",
                "Kyo's Player Stealth patch: enemies do not see or react to you unless you hit them. "
                "Bosses may still fight. Off by default; only here, not in the game's VR page.", [&] {
                    bool enabled = profile.non_aggro;
                    if (Checkbox("Enemies ignore me", &enabled)) Try([&] {
                        RequireStopped();
                        auto updated = profile;
                        updated.non_aggro = enabled;
                        SaveUiProfile(updated);
                        profile = std::move(updated);
                        status = enabled ? "Non-aggro mode on from the next launch."
                                         : "Non-aggro mode off from the next launch.";
                    });
                });
        if (Finds(nullptr, "effects crash protection skip dangerous sfx intel 12th gen crash "
                           "particles"))
            Row("Effects crash protection", "Recommended. Applies next launch.",
                "Skips effect code that crashes on Intel 12th Gen and newer. Some effects may be missing; turning it off can bring the crashes back.", [&] {
                    bool enabled = profile.intel_sfx_workaround;
                    if (Checkbox("Skip dangerous SFX", &enabled)) Try([&] {
                        RequireStopped();
                        auto updated = profile;
                        updated.intel_sfx_workaround = enabled;
                        SaveUiProfile(updated);
                        profile = std::move(updated);
                        status = enabled ? "Dangerous SFX skipped on the next launch."
                                         : "SFX protection off. Effect crashes may return.";
                    });
                });
    }
