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
            ImGui::TextWrapped("1. Up to four hunters: a host and three friends. Everyone uses the same mod version and turns on Co-op with friends.");
            ImGui::TextWrapped("2. One player selects Generate and shares the password privately. Everyone enters it and saves settings.");
            ImGui::TextWrapped("3. Ring from anywhere. The host rings the Beckoning Bell, guests ring the Small Resonant Bell, and guests join the host wherever they are. In a Chalice Dungeon, everyone must be in the same dungeon.");
        }
        const auto set_password = [&](const std::string &text) {
            Edit("friends_password", text);
        };
        if (Finds(nullptr, "online server co-op coop multiplayer summon bell friend friends password "
                           "play together"))
            Row("Co-op with friends", !friends_on ? "Off. Turn this on to play with a password."
                : password.empty() ? "Waiting for a password. No connection yet."
                                   : "Only friends using this password can join.",
                "Use the same mod version on every PC. On: the game goes online for this mode alone. "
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
                    : "Use up to 8 letters or digits to sync with Password Matching in the game.",
                "Use a dedicated group code. It is saved in vr.ini as plain text and can appear in "
                "the game's Network settings. Longer phrases stay in the launcher and VR page.",
                [&] {
                    if (TextField("##friends-password", password, "Same code as your friends"))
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
        // The partners' name and health bar over them (the user, 2026-12-29; the game: the HUD's
        // RemotePCTag clips, core/vr/bloodborne_enemy_bars.cpp; vr.ini ui_partner_tags, shown
        // unless it says off). Launcher only: the in-game VR page has no row for it.
        if (Finds(nullptr, "online co-op coop partner partners friend name names health hp bar bars "
                           "tag over head hide hidden hud")) {
            const bool shown = VR::Ini::PartnerTagsShown(Value("ui_partner_tags").value_or("1"));
            Row("Partner name and health bar",
                shown ? "Shown over the other hunters." : "Hidden. Your own health bar stays.",
                "Shown (the default): the game shows each co-op partner's name and health bar "
                "over them. Hidden: no name or bar over the other hunters, in VR and on a flat "
                "screen. Your own health bar and the boss's stay. Restart to apply.", [&] {
                    const int pick = Combo(shown ? "Shown" : "Hidden",
                                           {{"Shown", shown, true, ""}, {"Hidden", !shown, true, ""}});
                    if (pick == 0)
                        Edit("ui_partner_tags", std::nullopt);
                    else if (pick == 1)
                        Edit("ui_partner_tags", "0");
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
        const std::string seamless_value = Value("coop_seamless").value_or("1");
        const bool seamless = !(seamless_value == "0" || seamless_value == "false" ||
                                seamless_value == "off" || seamless_value == "no"); // (as the game reads it)
        if (Finds(nullptr, "online co-op coop seamless stay together partner boss death die lamp travel dream "
                           "play together bell chalice dungeon disconnect connection")) {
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
        const auto difficulty = Value("coop_difficulty").value_or("1");
        const int preset = difficulty == "0" ? 0 : difficulty == "2" ? 2 : difficulty == "3" ? 3 : 1;
        if (Finds(nullptr, "co-op coop difficulty host classic normal hard nightmare health hp stagger boss "
                           "enemy partner damage revive online aggression turning targeting")) {
            constexpr const char* labels[] = {"Classic", "Normal (default)", "Hard", "Nightmare"};
            Row("Co-op difficulty", "Choose how the hunt scales when you host.",
                "Classic stays close to the game's own co-op difficulty, with tougher bosses for three or "
                "four hunters. Normal adds more enemy health and stagger resistance for each guest, and "
                "enemies hit a little harder and turn faster. Hard and Nightmare add more of all that and "
                "longer revive waits. With four hunters, these three hit 5% harder still. Higher presets "
                "also make bosses turn faster, pause less and favor hunters who deal the most damage. "
                "Everyone needs this version, or the group gets only the game's own co-op scaling. Solo "
                "play is unchanged.", [&] {
                    const int pick = Combo(labels[preset], {
                        {labels[0], preset == 0, true, "Close to the game's own, with tougher bosses for 3 or 4. 20 s to revive. Each vial saves up to 10 s."},
                        {labels[1], preset == 1, true, "Tougher enemies that hit 10% harder. Mild boss pressure. 20 s to revive. Each vial saves up to 10 s."},
                        {labels[2], preset == 2, true, "Enemies hit 25% harder, bosses 15%. Shorter boss pauses. 30 s to revive. Each vial saves up to 10 s."},
                        {labels[3], preset == 3, true, "Enemies hit 35% harder, bosses 25%. Strongest boss pressure. 45 s to revive. Each vial saves up to 10 s."}});
                    if (pick >= 0)
                        Edit("coop_difficulty", std::to_string(pick), "1");
                });
        }
        const auto loot_on = [&](const char* key) {
            const auto value = Value(key).value_or("1");
            return value == "1" || value == "true" || value == "on" || value == "yes";
        };
        const auto loot_toggle = [&](const char* key, const char* label, bool available) {
            bool on = loot_on(key);
            ImGui::BeginDisabled(!available);
            if (Checkbox(label, &on))
                Edit(key, on ? "1" : "0", "1");
            ImGui::EndDisabled();
        };
        if (Finds(nullptr, "co-op coop online seamless independent enemy drops personal loot")) {
            Row("Independent enemy drops",
                seamless ? "Roll your own enemy loot as a guest." : "Requires Seamless co-op.",
                "Each hunter can find different supplies, materials and Blood Gems. Scripted "
                "rewards stay with the host. Requires CUSA03173 1.09. Restart to apply.", [&] {
                    loot_toggle("coop_independent_drops", "Enable##coop_independent_drops", seamless);
                });
        }
        const bool can_collect = seamless && loot_on("coop_independent_drops");
        if (Finds(nullptr, "co-op coop personal treasures world loot chests online seamless backups")) {
            Row("Personal treasures",
                can_collect ? "Collect your own loot in a friend's world."
                            : "Requires Seamless co-op and Independent enemy drops.",
                "Each hunter collects supported treasures and chest contents separately. "
                "What you take also counts in your own world. Requires a verified launcher "
                "backup. If verification fails, personal treasures stay off. Restart to apply.", [&] {
                    loot_toggle("coop_personal_treasures", "Enable##coop_personal_treasures", can_collect);
                });
        }
        if (Finds(nullptr, "co-op coop guest boss rewards sword hunter badge cleric beast online seamless")) {
            const bool rewards = can_collect && loot_on("coop_personal_treasures");
            Row("Guest boss rewards",
                rewards ? "Earn the Sword Hunter Badge together." : "Requires Personal treasures.",
                "Defeat Cleric Beast together to earn the badge once. Your own boss stays alive. "
                "Campaign keys and quest rewards stay with the host. Restart to apply.", [&] {
                    loot_toggle("coop_shared_boss_progression", "Sword Hunter Badge", rewards);
                });
        }
    }
