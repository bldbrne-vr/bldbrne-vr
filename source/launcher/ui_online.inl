// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
// LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
// changes under the same licence, and release any model trained on this file as it requires.
// Shared by the Windows and Linux ImGui launchers.
    // Online (the user, 2026-12-09: "an ONLINE tab which would have the server, boss health and
    // enemy health"). Co-op is part of the build: choosing online in the game is all it takes.
    // Co-op with friends (the user, 2026-12-10: "Launcher password box"): friends who type the same
    // password find each other with no server (the game: core/libraries/np/friends/friends_coop.cpp).
    // On by default (the user, 2026-12-13: "coop with friends needs to be ON by default"): with no
    // password nothing goes online. On = the key left out, Off = "0".
    // Both launchers sleep between events. ImGui's frame clock can lag behind
    // during that sleep, so expire this confirmation in real time.
    std::optional<std::chrono::steady_clock::time_point> password_copied_until;

    void OnlineTab() {
        const bool friends_on = VR::Ini::FriendsCoopOn(Value("friends_coop").value_or("1"));
        std::string password = Value("friends_password").value_or("");
        if (needle.empty()) {
            ImGui::TextColored(gold, "Play with friends");
            ImGui::TextWrapped("1. Use the same mod version and turn on Co-op with friends.");
            ImGui::TextWrapped("2. One player selects Generate and shares the password privately. Everyone enters it and saves settings.");
            ImGui::TextWrapped("3. Meet in the same area. The host rings the Beckoning Bell. Guests ring the Small Resonant Bell.");
        }
        const auto set_password = [&](const std::string &text) {
            Edit("friends_password", text.empty() ? std::nullopt : std::optional<std::string>(text));
        };
        if (Finds(nullptr, "online server co-op coop multiplayer summon bell friend friends password "
                           "play together"))
            Row("Co-op with friends", !friends_on ? "Off. Turn this on to play with a password."
                : password.empty() ? "Waiting for a password. No connection yet."
                                   : "Only friends using this password can join.",
                "Use the same mod version on both PCs. On: the game goes online for this mode alone. "
                "Ring a bell in the game as usual: you "
                "meet only players with the same password. To find each other the games leave small "
                "locked notes on free public relays (ntfy.sh, EMQX, Mosquitto) and ask Google's and "
                "Cloudflare's address services for your internet address; once summoned, the two "
                "games talk to each other directly. Off: the game's own online settings decide.", [&] {
                    const int pick = Combo(friends_on ? "On" : "Off",
                                           {{"On", friends_on, true, ""}, {"Off", !friends_on, true, ""}});
                    if (pick == 0)
                        Edit("friends_coop", std::nullopt);
                    else if (pick == 1)
                        Edit("friends_coop", "0");
                });
        if (Finds(nullptr, "online co-op coop friend friends password code play together"))
            Row("Password",
                friends_on && password.empty()
                    ? "Type a new password or select Generate, then share it with your friends."
                    : "Your friends type the same words. Capitals and extra spaces do not matter.",
                "Saved in vr.ini as plain text, so never use a password from anything else. It never "
                "leaves this PC: it locks the notes and names your meeting place.",
                [&] {
                    if (TextField("##friends-password", password, "Same words as your friends"))
                        set_password(password);
                },
                [&] {
                    if (SmallButton("Generate")) {
                        password = FriendsPassword();
                        set_password(password);
                    }
                    ImGui::SameLine();
                    ImGui::BeginDisabled(password.empty());
                    if (SmallButton("Copy")) {
                        ImGui::SetClipboardText(password.c_str());
                        constexpr int duration_ms = 600;
                        password_copied_until = std::chrono::steady_clock::now() +
                                                std::chrono::milliseconds(duration_ms);
#ifndef _WIN32
                        Send("redraw-after", duration_ms);
#endif
                        status = HasUiEdits() ? "Password copied. Save your settings before playing."
                                              : "Password copied. Send it to your friends.";
                    }
                    if (password_copied_until && std::chrono::steady_clock::now() < *password_copied_until)
                        ImGui::SetTooltip("Copied to clipboard");
                    ImGui::EndDisabled();
                });
        if (Finds(nullptr, "online co-op coop friend friends name nickname id play together")) {
            std::string name = Value("friends_name").value_or("");
            Row("Your name", "What your partner sees: letters, numbers, - and _ (3 to 16).",
                "Leave blank for a Hunter name that stays the same on this PC and profile. Choose a name different "
                "from your friends'.", [&] {
                    if (TextField("##friends-name", name, "Hunter and 4 digits")) {
                        const auto clean = FriendsName(name);
                        Edit("friends_name", clean.empty() ? std::nullopt : std::optional<std::string>(clean));
                    }
                });
        }
        if (Finds(nullptr, "online friends router port mapping multiplayer connection UPnP NAT-PMP PCP")) {
            const bool mapping = Value("friends_port_mapping").value_or("1") != "0";
            Row("Automatic port mapping",
                "Auto only tries a temporary UDP port if a summon stalls. Restart to apply.",
                "Auto asks your router to open the game's UDP port to the internet for up to "
                "five minutes at a time. Uses UPnP, PCP or NAT-PMP. Choose Off on networks "
                "you don't manage. Direct connections work with either setting.", [&] {
                    const int pick = Combo(mapping ? "Auto" : "Off",
                                           {{"Off", !mapping, true, ""}, {"Auto", mapping, true, ""}});
                    if (pick == 0)
                        Edit("friends_port_mapping", "0");
                    else if (pick == 1)
                        Edit("friends_port_mapping", std::nullopt);
                });
        }
        if (Finds(nullptr, "online community chalice dungeons glyphs noxde altar")) {
            // On by default (the user, 2026-12-14): off is friends_glyphs=0.
            const bool enabled = Value("friends_glyphs").value_or("1") != "0";
            Row("Community Chalice glyphs",
                !friends_on
                    ? "Turn on co-op to search at a Ritual Altar. No password needed."
                    : "Search at a Ritual Altar. No password or partner needed.",
                "Includes four-character story glyphs and eight-character community glyphs. "
                "Additional layouts from Noxde's catalog are downloaded once from GitHub "
                "and cached on this PC. Some dungeons are modified by "
                "players. Back up your save before exploring. Remove cummmfpk from the altar "
                "before switching to an older build. Takes effect on restart.", [&] {
                    const int pick = Combo(enabled ? "On" : "Off",
                                           {{"Off", !enabled, true, ""}, {"On", enabled, true, ""}});
                    if (pick == 0)
                        Edit("friends_glyphs", "0");
                    else if (pick == 1)
                        Edit("friends_glyphs", std::nullopt);
                });
        }
        // Seamless co-op (the user, 2026-12-11: "2 people truly playing long form together"; the game:
        // core/vr/bloodborne_seamless.cpp, vr.ini coop_seamless, on unless "0").
        if (Finds(nullptr, "online co-op coop seamless stay together partner boss death die lamp travel dream "
                           "play together bell chalice dungeon disconnect connection")) {
            const std::string seamless_value = Value("coop_seamless").value_or("1");
            const bool seamless = !(seamless_value == "0" || seamless_value == "false" ||
                                    seamless_value == "off" || seamless_value == "no"); // (as the game reads it)
            Row("Seamless co-op", "Co-op lasts through boss kills, deaths and the Hunter's Dream.",
                "Every player in the group needs it on. A boss kill keeps your partner. If one of you "
                "dies, they get back up beside the other (in a boss fight, once the boss is down); if "
                "you both die, you both wake at your lamp and co-op ends. A load into another area "
                "takes your partner along, with the host's world (bosses, shortcuts, doors). With "
                "Co-op with friends on: the host can travel between lit lamps from the VR lamp menu "
                "(no rest); in the Hunter's Dream each of you is in your own Dream with "
                "your own Doll, and when the host leaves by a lamp the partner goes there too and both "
                "bells ring by themselves; if the connection drops, both bells ring by themselves for "
                "a few minutes until you are back together; if you were a guest and your game closed, "
                "start it again with the same name and password and ring the Small Resonant Bell; in a "
                "Chalice Dungeon, enter the same one and the bells ring there; and bells work where an "
                "area's boss is dead. Off: the game's usual co-op.", [&] {
                    const int pick = Combo(seamless ? "On" : "Off",
                                           {{"On", seamless, true, ""}, {"Off", !seamless, true, ""}});
                    if (pick == 0)
                        Edit("coop_seamless", std::nullopt);
                    else if (pick == 1)
                        Edit("coop_seamless", "0");
                });
        }
        // Allow connections (the user, 2026-12-13; the game: core/vr/bloodborne_seamless.cpp
        // AllowJoinsTick, vr.ini coop_allow_joins, off unless "1"; live in the game's VR page too).
        // (Hidden and off for now: the user, 2026-12-13, "let's hide that and deactivate it for now".)
        constexpr bool allow_connections_shown = false;
        if (allow_connections_shown &&
            Finds(nullptr, "online co-op coop allow connections join summon beckoning bell resonant insight "
                           "madman knowledge host world friends")) {
            const bool allow = Value("coop_allow_joins").value_or("0") == "1";
            Row("Allow connections", "Friends ringing a Small Resonant Bell join you, no Insight.",
                "With Co-op with friends on and the game online, your Beckoning Bell rings by itself "
                "while you are out in the world: a friend with the same password who rings the Small "
                "Resonant Bell is summoned to you, and no Insight is used. It is quiet in the Hunter's "
                "Dream, in a boss fight and when your world is full, and starts again by itself after "
                "a death or a load. While it rings, Bell-Ringing Women can appear, as when you ring the "
                "Beckoning Bell yourself. Bells you ring yourself work as before. Needs Seamless co-op "
                "on. Also on the Co-op tab of the in-game VR settings.", [&] {
                    const int pick = Combo(allow ? "On" : "Off",
                                           {{"Off", !allow, true, ""}, {"On", allow, true, ""}});
                    if (pick == 0)
                        Edit("coop_allow_joins", std::nullopt);
                    else if (pick == 1)
                        Edit("coop_allow_joins", "1");
                });
        }
        const auto health = [&](const char *label, const char *help, const char *key, int fallback,
                                const char *words) {
            if (!Finds(nullptr, words))
                return;
            const auto value = Value(key);
            int shown = fallback;
            if (value) {
                try {
                    shown = std::clamp(std::stoi(*value), 0, 150);
                } catch (...) {
                }
            }
            std::string text = shown == 0 ? std::string("Off") : "+" + std::to_string(shown) + " %";
            if (!value)
                text += "  (default)";
            Row(label, help,
                "Your group uses the host's percentages once every player confirms support. "
                "Set this to Off to use the game's usual health when you host.", [&] {
                    int slider = shown;
                    if (StepSlider(slider, 0, 150, 2, text))
                        Edit(key, std::to_string(slider), std::to_string(fallback));
                    if (ImGui::IsItemClicked(ImGuiMouseButton_Right))
                        Edit(key, std::nullopt);
                    Details("Right-click to restore the default.");
                });
        };
        health("Boss health with a partner", "Bosses have this much more health when you host a compatible co-op group.",
               "coop_boss_hp_pct", 66, "boss health hp co-op coop partner difficulty online harder");
        health("Enemy health with a partner", "Other enemies have this much more health when you host a compatible co-op group.",
               "coop_enemy_hp_pct", 44, "enemy enemies health hp co-op coop partner difficulty online harder");
    }
