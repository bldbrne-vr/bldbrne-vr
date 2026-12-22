// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <array>
#include <memory>
#include <optional>
#include <string>

#include "common/types.h"

namespace ShadNet {
class ShadNetClient;
} // namespace ShadNet

// Co-op with friends and no server of our own.
// Friends type the same password. Each player's emulator does locally what the shadNet server and
// the game's own servers did: sign-in, matchmaking rooms and their events, the bells' summon signs,
// and the game's web services (an HTTP service of its own on 127.0.0.1). The players' emulators
// find each other through public relays (an ntfy-style publish / poll API) that carry only a few
// small setup messages, encrypted with a key from the password, under a room name also from the
// password. Play traffic then goes directly between the players, as before.
//
// Settings (step 1 of the prototype: environment; the launcher later):
//   BBVR_FRIENDS_PASSWORD   the shared password; set = this mode
//   BBVR_FRIENDS_RELAYS     relay base URLs, comma separated (http://127.0.0.1:31600 for tests)
//   BBVR_FRIENDS_NAME       the online name the others see (letters, digits, - and _, 3 to 16)
namespace Libraries::Np::Friends {

[[nodiscard]] bool Enabled();
// Our local game service runs (a password, or the community Chalice glyphs with no password).
[[nodiscard]] bool ServiceOn();
// Once, before anything online: the keys, the relays, the emulator's own web service.
void Start();
[[nodiscard]] const std::string& OnlineName();
[[nodiscard]] u64 AccountId();
// The emulator's own service, for the web API and the game's web addresses.
[[nodiscard]] std::string ServiceBase();
// host_overrides.json entries that send every game web address to the service.
[[nodiscard]] std::string HostOverridesJson();
// The in-game VR page's Co-op tab (core/vr/vr_page_runtime.cpp): friends_coop and
// friends_password as vr.ini has them, with the page's changes this run.
[[nodiscard]] std::string PageValue(const std::string& key);
// Distinguish a deliberate clear from a missing setting. Never mirror a test override.
std::optional<std::string> SavedPassword();
// Name that needs its profile tag again when a live password is saved.
[[nodiscard]] std::string ProfileNameBase();
// The page's change (the page saves it to vr.ini). A new password moves this run to its room at
// once when it plays co-op with friends, else it counts from the next start. Returns the help
// line to show ("" when nothing to say).
std::string SetPageValue(const std::string& key, const std::string& value);
// Only for first contact. Both address and port are in network byte order.
bool KnownSignalSource(const std::string& name, u32 addr_nbo, u16 port_nbo);
// Unanswered attempts only. Both values are in network byte order. A verified
// shared-IP route, late STUN result or confirmed guest route may change the address.
// Late discovery resets the retry count, never the handshake deadline.
// Connection 0 selects a Matching2 candidate without starting negotiation.
u16 RetryPort(const std::string& name, u32& addr_nbo, u16 port_nbo, unsigned& attempt, s32 connection);
bool TakeReturnPath(const std::string& name, u32 addr_nbo, u16 port_nbo, s32 connection, u64 nonce);
// Only for a pending native handoff. Keep a verified room connection pinned.
struct GuestCandidate {
    u32 addr_nbo{};
    u16 port_nbo{};
};
u32 GuestRouteRevision();
GuestCandidate AlternateGuestRoute(u64 room, u32 member, u64 joined_at, bool prefer_lan = true);
void NoteDirectMember(u64 room, u32 member, u64 joined_at, u32 addr_nbo, u16 port_nbo);
void NoteAlternateGuest(u64 room, u32 member, u64 joined_at, u32 addr_nbo, u16 port_nbo);
// Seamless co-op notes between friends that need no game link (core/vr/bloodborne_seamless.cpp:
// "dream_exit" = the lamp a host leaves his Hunter's Dream by, for his guest to meet him there).
// Nothing when friends co-op is off. Any thread.
void SendSeamlessNote(const std::string& event, s64 value);
[[nodiscard]] bool TakeSeamlessNote(std::string& event, s64& value);
// While the bells ring for a rejoin after the Dream trips: our matcher lets signs match from any
// map block or region (the guest may stand at another lamp of his own).
// same_area: inside a Chalice Dungeon the game's own area match stays (the same dungeon), the partner
// filter alone is added.
void SetSeamlessRejoin(bool on, bool same_area = false, u64 origin = 0);
[[nodiscard]] u32 LogoutCount();
// Game thread, when the character who owned the reconnect leaves play.
void ForgetRejoinParty();
// Called once on a lost direct link. Only a confirmed Friends membership in this room can rejoin.
[[nodiscard]] int DisconnectPartySize(u64 room, bool host);
// Latest fresh direct hello by Matching2 member ID (slot 1 is the owner).
struct RejoinLinks {
    u64 room{};
    std::array<s64, 32> seen{};
};
struct RejoinPresence {
    u32 live{}; // one stable bit per original guest
    bool complete{};
};
[[nodiscard]] RejoinPresence DisconnectPresence(u64 origin, const RejoinLinks& links,
                                                s64 retained_since = 0);
void StartRouterMapping();
void SignIn(const std::shared_ptr<ShadNet::ShadNetClient>& client);
void SignOut(const std::shared_ptr<ShadNet::ShadNetClient>& client);

} // namespace Libraries::Np::Friends
