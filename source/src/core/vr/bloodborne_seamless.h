// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include <cstddef>
#include <optional>
#include <string>

#include "common/types.h"
#include "core/vr/coop_down.h"

namespace Libraries::Net { struct P2PSidePeerInfo; }
namespace VR::Coop { struct ModeVisit; }

// Seamless co-op (the user, 2026-12-11), step 1: a boss kill no longer ends the session. Only
// while every player of the session runs a build of ours with it on (vr.ini coop_seamless,
// VR_COOP_SEAMLESS); otherwise each game ends the session as the plain game does.
namespace VR::Bloodborne {

// Queue a VR settings edit. The game thread mirrors password changes into Network settings.
std::string SetFriendsSetting(const std::string& key, const std::string& value);
// Native Network settings and the boss clear's Lua steps (CUSA03173 1.09), VR and flat alike.
void InstallSeamless(u64 base, u64 size);
// Configured at startup, before a partner joins.
[[nodiscard]] bool SeamlessEnabled();
// From CoopNotePeers (game thread, the main player alive or not): the players the game sends to
// now. Sends our "on", decides whether the session is kept, runs the unlocks after a kept clear.
void SeamlessNotePeers(s64 now, const Libraries::Net::P2PSidePeerInfo* peers, int n);
// The VR page posts a request. Only the game thread validates and moves the hunter.
// A repeated click returns nullptr, leaving the current notice alone.
const char* RequestRegroup();
const char* TakeRegroupNotice();
// Every main-player pose in flat mode, independent of the much slower network heartbeat.
void SeamlessFlatAssistTick(s64 now);
// From the side channel's handler (receive thread): true when the packet was a seamless one.
bool SeamlessPacket(u32 addr, u16 port, const u8* data, std::size_t size);
// We are in a session that is kept through loads (a partner's frames stop while one of us loads:
// he is still here). Any thread.
[[nodiscard]] bool SeamlessKept();
// Game thread, only while receiving or holding a co-op mode.
[[nodiscard]] VR::Coop::ModeVisit ReadModeVisit(s64 now);
// A downed co-op partner's body is kept in sight (bloodborne_seamless.cpp DownedBodyTick): called
// where a character's pose is written. Nothing for anyone else.
void SeamlessKeepDownedBody(u8* chr);
// Game thread. A remote hunter's native healing pulse in our world.
void SeamlessChoirBell(u32 caster, const CoopDown::ChoirBell& pulse);
// The game's own Online / Offline (GameMan+0x1590, IsOnlineMode); true before the game is up.
[[nodiscard]] bool GameOnlineMode();

// A Blood Vial for the partner (the user, 2026-12-14). The partner the vial's stab reached, as the
// co-op tick last read him (coop_down.h PartnerBody, at most 250 ms old): down, full, in a boss
// fight, room member. Any thread (bloodborne_heal.cpp GiveVial, the main player's update).
[[nodiscard]] bool SeamlessGiveTarget(u64 token, VR::CoopDown::PartnerBody& out);
// On a free player update, process at most one heal or local vial return.
[[nodiscard]] std::optional<CoopVial::Heal> SeamlessTakeHeal(u8* player);
// Only after the game has accepted a heal or shortened the revive timer.
void SeamlessVialApplied(const CoopVial::Heal& heal, s64 cut_ns = 0);
// paid_by is the local actor handle if the inventory count dropped by one, otherwise zero.
void SeamlessSendVial(const VR::CoopDown::PartnerBody& target, u32 paid_by);
void SeamlessVialRejected(const CoopVial::Heal& heal, bool down);

} // namespace VR::Bloodborne
