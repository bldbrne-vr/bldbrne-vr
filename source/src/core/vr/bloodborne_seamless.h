// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include <cstddef>

#include "common/types.h"

namespace Libraries::Net { struct P2PSidePeerInfo; }

// Seamless co-op (the user, 2026-12-11), step 1: a boss kill no longer ends the session. Only
// while every player of the session runs a build of ours with it on (vr.ini coop_seamless,
// VR_COOP_SEAMLESS); otherwise each game ends the session as the plain game does.
namespace VR::Bloodborne {

// The boss clear's three Lua steps (CUSA03173 1.09); VR and flat alike, once.
void InstallSeamless(u64 base, u64 size);
// From CoopNotePeers (game thread, the main player alive or not): the players the game sends to
// now. Sends our "on", decides whether the session is kept, runs the unlocks after a kept clear.
void SeamlessNotePeers(s64 now, const Libraries::Net::P2PSidePeerInfo* peers, int n);
// From the side channel's handler (receive thread): true when the packet was a seamless one.
bool SeamlessPacket(u32 addr, u16 port, const u8* data, std::size_t size);
// We are in a session that is kept through loads (a partner's frames stop while one of us loads:
// he is still here). Any thread.
[[nodiscard]] bool SeamlessKept();
// The game's own Online / Offline (GameMan+0x1590, IsOnlineMode); true before the game is up.
[[nodiscard]] bool GameOnlineMode();

} // namespace VR::Bloodborne
