// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-FileCopyrightText: 2026 Wozzardman (shadp2p)
// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later

#include "core/libraries/np/np_matching2/room_authority.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>

#include "common/logging/log.h"
#include "core/libraries/network/net.h"
#include "core/libraries/network/sockets.h"
#include "core/libraries/np/friends/friends_coop.h"
#include "core/libraries/np/np_error.h"
#include "core/libraries/np/np_matching2/friends_handshake.h"
#include "core/libraries/np/np_matching2/np_matching2_internal.h"
#include "core/libraries/np/np_matching2/np_matching2_mm.h"
#include "core/libraries/np/np_matching2/np_matching2_signaling.h"
#include "core/libraries/np/np_signaling/np_signaling_stubs.h"

namespace Libraries::Np::NpMatching2 {

namespace {

constexpr s32 kMatching2ConnInactive = 0;
constexpr s32 kMatching2ConnPending = 1;
constexpr s32 kMatching2ConnActive = 2;
constexpr auto kMatching2StunPingInterval = std::chrono::seconds(5);

std::atomic<bool> g_matching2_stop{false};
std::mutex g_matching2_thread_mutex;
std::thread g_matching2_thread;

#pragma pack(push, 1)
struct Matching2HandshakePacket {
    u8 magic[4] = {'S', 'H', 'A', 'D'};
    u8 type = 0x21;
    u8 kind = 0;
    u64 room_id = 0;
    u16 from_member_id = 0;
    u16 to_member_id = 0;
    u8 online_id_from[16]{};
    u32 mapped_addr = 0;
    u16 mapped_port = 0;
    u16 reserved = 0;
    u64 nonce = 0;
};
#pragma pack(pop)
static_assert(sizeof(Matching2HandshakePacket) == 0x32);

#pragma pack(push, 1)
struct Matching2StunPing {
    u8 cmd = 0x01;
    u8 online_id[ORBIS_NP_ONLINEID_MAX_LENGTH]{};
    u32 local_ip = 0;
};
#pragma pack(pop)
static_assert(sizeof(Matching2StunPing) == 21);

bool HasMatching2Magic(const Matching2HandshakePacket& pkt) {
    return pkt.magic[0] == 'S' && pkt.magic[1] == 'H' && pkt.magic[2] == 'A' &&
           pkt.magic[3] == 'D' && pkt.type == 0x21;
}

std::string OnlineIdToString(const Libraries::Np::OrbisNpOnlineId& online_id) {
    char buf[ORBIS_NP_ONLINEID_MAX_LENGTH + 1]{};
    std::memcpy(buf, online_id.data, ORBIS_NP_ONLINEID_MAX_LENGTH);
    return std::string(buf);
}

bool ShouldConnectToPeer(const RoomCache& room, OrbisNpMatching2RoomMemberId self,
                         OrbisNpMatching2RoomMemberId peer) {
    if (peer == 0 || peer == self) {
        return false;
    }
    if (room.signaling_type == ORBIS_NP_MATCHING2_SIGNALING_TYPE_NONE) {
        return false;
    }
    if (room.signaling_type == ORBIS_NP_MATCHING2_SIGNALING_TYPE_STAR &&
        room.signaling_main_member != 0) {
        return self == room.signaling_main_member || peer == room.signaling_main_member;
    }
    return true;
}

bool ResolvePeerEndpoint(const MemberCache& member, PeerInfo& peer) {
    if (peer.addr != 0 && peer.port != 0) {
        return true;
    }
    if (member.addr != 0 && member.port != 0) {
        peer.addr = member.addr;
        peer.port = member.port;
        if (peer.online_id.data[0] == 0) {
            peer.online_id = member.np_id.handle;
        }
        return true;
    }

    if (peer.online_id.data[0] == 0) {
        peer.online_id = member.np_id.handle;
    }
    return peer.addr != 0 && peer.port != 0;
}

void MarkMatching2PeerActive(ContextObject& ctx, OrbisNpMatching2RoomId room_id,
                             OrbisNpMatching2RoomMemberId member_id, u64 joined_at) {
    if (member_id == 0 || member_id == ctx.my_member_id) {
        return;
    }

    PeerInfo& peer = ctx.peers[member_id];
    peer.member_id = member_id;
    const bool first_active = peer.status != kMatching2ConnActive;
    const bool friends = Friends::Enabled();
    if (first_active && friends) {
        auto& retry = peer.rebind;
        if (retry.addr != peer.addr || retry.port != peer.port)
            retry.request = 0;
        retry.until = peer.handshake.deadline;
    }
    peer.lookup_id = 0;
    peer.status = kMatching2ConnActive;
    peer.handshake.deadline = {};

    // Publish the confirmed endpoint, which may differ from the room roster.
    UpdateOwnerEndpoint(ctx.ctx_id, room_id, member_id, peer.addr, peer.port);
    if (friends) {
        Friends::NoteDirectMember(room_id, member_id, joined_at, peer.addr, peer.port);
        if (first_active && member_id > 1 && ctx.my_member_id > 1) {
            peer.handoff.started = std::chrono::steady_clock::now();
            peer.handoff.revision = Friends::GuestRouteRevision();
        }
    }
    if (first_active && !peer.sent_established) {
        peer.sent_established = true;
        QueueMatching2SignalingEvent(ctx, room_id, member_id,
                                     ORBIS_NP_MATCHING2_SIGNALING_EVENT_ESTABLISHED, ORBIS_OK);
        LOG_INFO(Lib_NpMatching2,
                 "Matching2 signaling established: ctx={} room={} member={} addr={:#x}:{}",
                 ctx.ctx_id, room_id, member_id, peer.addr, Libraries::Net::sceNetNtohs(peer.port));
    }
}

bool SendMatching2Handshake(ContextObject& ctx, OrbisNpMatching2RoomId room_id,
                            OrbisNpMatching2RoomMemberId member_id, Matching2HandshakeKind kind,
                            u64 nonce, u32 reply_addr = 0, u16 reply_port = 0) {
    auto room_it = ctx.room_cache.find(room_id);
    if (room_it == ctx.room_cache.end()) {
        return false;
    }
    auto member_it = room_it->second.members.find(member_id);
    if (member_it == room_it->second.members.end()) {
        return false;
    }

    PeerInfo& peer = ctx.peers[member_id];
    peer.member_id = member_id;
    if (!reply_addr && !ResolvePeerEndpoint(member_it->second, peer)) {
        peer.handshake.last_send = std::chrono::steady_clock::now();
        RequestPeerAddress(peer, OnlineIdToString(peer.online_id));
        return false;
    }

    Matching2HandshakePacket pkt{};
    pkt.kind = static_cast<u8>(kind);
    pkt.room_id = room_id;
    pkt.from_member_id = ctx.my_member_id;
    pkt.to_member_id = member_id;
    std::memcpy(pkt.online_id_from, ctx.online_id.data, ORBIS_NP_ONLINEID_MAX_LENGTH);
    pkt.mapped_addr = Net::GetP2PAdvertisedAddr();
    pkt.mapped_port = Net::GetP2PConfiguredPort() != 0
                          ? Libraries::Net::sceNetHtons(Net::GetP2PConfiguredPort())
                          : 0;

    const u32 addr = reply_addr ? reply_addr : peer.addr;
    const u16 port = reply_addr ? reply_port : peer.port;
    const bool check = kind == Matching2HandshakeKind::Check && nonce == peer.nonce;
    const bool pending_check = check && peer.status == kMatching2ConnPending && Friends::Enabled();
    const auto wire_nonce = pending_check ? peer.checks.Nonce({addr, port}, nonce) : nonce;
    pkt.nonce = wire_nonce;
    const int rc = Net::P2PMatching2SendTo(&pkt, sizeof(pkt), addr, port);
    const auto now = std::chrono::steady_clock::now();
    if (!reply_addr || (addr == peer.addr && port == peer.port) ||
        (kind == Matching2HandshakeKind::Check && !peer.checks.next))
        peer.handshake.last_send = now;
    if (check && (rc >= 0 || !Friends::Enabled())) {
        peer.checks.Sent({addr, port}, wire_nonce);
        peer.last_check_send = now;
    }
    LOG_DEBUG(Lib_NpMatching2,
              "Matching2 handshake send kind={} ctx={} room={} {}->{} dst={:#x}:{} rc={}",
              static_cast<u8>(kind), ctx.ctx_id, room_id, ctx.my_member_id, member_id, addr,
              Libraries::Net::sceNetNtohs(port), rc);
    return rc >= 0;
}

u64 HandshakeNonce(const ContextObject& ctx, OrbisNpMatching2RoomMemberId member_id,
                   std::chrono::steady_clock::time_point now) {
    const u64 value = static_cast<u64>(now.time_since_epoch().count()) ^
                      (static_cast<u64>(ctx.ctx_id) << 48) ^ (static_cast<u64>(member_id) << 16);
    return value ? value : 1;
}

ContextObject* FindContextForMatching2Packet(const Matching2HandshakePacket& pkt) {
    for (u32 id = 1; id <= ContextManager::kMaxContexts; ++id) {
        ContextObject* ctx =
            ContextManager::Instance().Get(static_cast<OrbisNpMatching2ContextId>(id));
        if (!ctx || !ctx->started || ctx->room_id != pkt.room_id || ctx->my_member_id != pkt.to_member_id) {
            continue;
        }
        if (ctx->room_cache.find(static_cast<OrbisNpMatching2RoomId>(pkt.room_id)) !=
            ctx->room_cache.end()) {
            return ctx;
        }
    }
    return nullptr;
}

// Only a contested join uses these paths. The original deadline is never
// extended. A receipt settles the choice between two verified endpoints.
static void SelectVerifiedPort(ContextObject& ctx, PeerInfo& peer, u64 joined_at, u16 port) {
    if (peer.port == port)
        return;
    peer.port = port;
    peer.last_check_send = {};
    MarkMatching2PeerActive(ctx, ctx.room_id, peer.member_id, joined_at);
}

// Only a receipt-backed route needs retries. Both peers have completed by
// then, so losing this check cannot be recovered by a normal join retry.
static void AllowVerificationRetries(PeerInfo& peer, HandshakeTimer::Time now) {
    peer.rebind.verification_retries = 2;
    peer.handshake.last_send = now;
}

static void HandlePortReceipt(ContextObject& ctx, PeerInfo& peer, u64 joined_at, u32 addr,
                              u16 port, u64 request, HandshakeTimer::Time now) {
    using Phase = PeerInfo::PortPhase;
    auto& retry = peer.rebind;
    if (!request || request != retry.request || now >= retry.until || addr != peer.addr)
        return;
    if (!retry.candidate && port != peer.port) {
        // The retry itself may have been lost. Its receipt can nominate a
        // port on this address, never select it without a fresh challenge.
        retry.candidate = port;
    }
    if (retry.phase == Phase::Moved && port == peer.port) {
        // The NAT may have switched back while this receipt was in flight.
        // Keep the confirmed port, but allow one check of the previous route
        // after the receipt. Duplicate receipts can't restart the timer.
        if (!retry.move_confirmed) {
            retry.move_confirmed = true;
            retry.challenge = 0;
            peer.handshake.last_send = now;
        }
        return;
    }
    if (port != peer.port && retry.phase != Phase::Moved) {
        if (port != retry.candidate || retry.phase == Phase::VerifyReceipt)
            return;
        if (retry.phase == Phase::Fallback && retry.challenge) {
            // The cross-check is already on its way.
            if (!retry.move_confirmed) {
                retry.move_confirmed = true;
                AllowVerificationRetries(peer, now);
            }
            return;
        }
        // A receipt may overtake the first proof or follow a cross-check
        // that just moved us off the winning port. Only the first move
        // gets a fallback, so a late receipt cannot start another cycle.
        retry.port = retry.phase == Phase::Original ? peer.port : 0;
        retry.phase = Phase::VerifyReceipt;
        const auto previous = retry.challenge;
        retry.challenge = HandshakeNonce(ctx, peer.member_id, now);
        if (retry.challenge == previous) // Same clock tick as the PortCheck.
            retry.challenge = previous > 1 ? previous - 1 : 2;
        AllowVerificationRetries(peer, now);
        SendMatching2Handshake(ctx, ctx.room_id, peer.member_id, Matching2HandshakeKind::Check,
                               retry.challenge, addr, port);
        return;
    }
    if (port == peer.port || port == retry.port || port == retry.candidate) {
        // A receipt on the original port settles the join even if a delayed
        // retry on another mapping has not reached us yet.
        SelectVerifiedPort(ctx, peer, joined_at, port);
        retry.SettleRoute();
    }
}

static void HandleAlternatePort(ContextObject& ctx, PeerInfo& peer, u64 joined_at,
                                Matching2HandshakeKind kind, u32 addr, u16 port, u64 nonce,
                                HandshakeTimer::Time now) {
    using Phase = PeerInfo::PortPhase;
    using Kind = Matching2HandshakeKind;
    auto& retry = peer.rebind;
    if (addr != peer.addr || now >= retry.until || !retry.request)
        return;
    const auto send = [&](Kind type, u64 token, u16 destination) {
        SendMatching2Handshake(ctx, ctx.room_id, peer.member_id, type, token, addr, destination);
    };
    if (kind == Kind::Check && nonce == retry.request) {
        if (retry.phase == Phase::Fallback) {
            if (port != retry.candidate)
                return;
            if (retry.challenge) {
                // Preserve an in-flight proof across duplicate retries.
                send(Kind::Check, retry.challenge, port);
                return;
            }
            // After the cross-check the partner can still need its final
            // ACK on the other port. Only a pending peer answers PortCheck.
            retry.phase = Phase::Original;
            retry.candidate = 0;
        }
        if (retry.phase == Phase::Original) {
            if (retry.candidate != port) {
                retry.candidate = port;
                retry.challenge = HandshakeNonce(ctx, peer.member_id, now);
            }
            send(Kind::PortCheck, retry.challenge, port);
        }
        return;
    }
    if (kind != Kind::CheckAck || !nonce || nonce != retry.challenge)
        return;
    if (retry.phase == Phase::Moved && port == retry.port) {
        // The old route answered, but it may only be briefly available.
        // Keep both proofs while checking whether the new route survived.
        retry.phase = Phase::Fallback;
        retry.challenge = HandshakeNonce(ctx, peer.member_id, now);
        if (retry.move_confirmed)
            AllowVerificationRetries(peer, now);
        SelectVerifiedPort(ctx, peer, joined_at, port);
        send(Kind::Check, retry.challenge, retry.candidate);
    } else if (port == retry.candidate) {
        if (retry.phase == Phase::Fallback) {
            retry.candidate = peer.port;
            retry.port = port;
            retry.challenge = 0;
            retry.verification_retries = 0;
            SelectVerifiedPort(ctx, peer, joined_at, port);
        } else if (retry.phase == Phase::VerifyReceipt) {
            SelectVerifiedPort(ctx, peer, joined_at, port);
            if (retry.port) {
                retry.phase = Phase::Moved;
                retry.move_confirmed = true;
                retry.challenge = 0;
                retry.verification_retries = 0;
                peer.handshake.last_send = now;
            } else {
                retry.SettleRoute();
            }
        } else if (retry.phase == Phase::Original) {
            retry.port = peer.port;
            retry.phase = Phase::Moved;
            retry.move_confirmed = false;
            retry.challenge = 0;
            SelectVerifiedPort(ctx, peer, joined_at, port);
            send(Kind::CheckAck, retry.request, port);
        }
    }
}

void HandleMatching2HandshakePacket(u32 from_addr, u16 from_port,
                                    const Matching2HandshakePacket& pkt) {
    if (!HasMatching2Magic(pkt)) {
        return;
    }

    std::lock_guard room_lock(room_state_mutex);
    ContextObject* ctx = FindContextForMatching2Packet(pkt);
    if (!ctx) {
        LOG_DEBUG(Lib_NpMatching2, "Matching2 handshake: no ctx for room={} to_member={}",
                  pkt.room_id, pkt.to_member_id);
        return;
    }

    const auto room_id = static_cast<OrbisNpMatching2RoomId>(pkt.room_id);
    const auto member_id = static_cast<OrbisNpMatching2RoomMemberId>(pkt.from_member_id);
    auto room_it = ctx->room_cache.find(room_id);
    if (room_it == ctx->room_cache.end() ||
        !ShouldConnectToPeer(room_it->second, ctx->my_member_id, member_id)) {
        return;
    }

    const auto kind = static_cast<Matching2HandshakeKind>(pkt.kind);
    const auto member = room_it->second.members.find(member_id);
    if (kind < Matching2HandshakeKind::Offer || kind > Matching2HandshakeKind::PortReceipt ||
        member == room_it->second.members.end())
        return;
    const bool friends = Friends::Enabled();
    if (friends && (!from_addr || !from_port ||
                    (kind == Matching2HandshakeKind::CheckAck && !pkt.nonce) ||
                    std::strncmp(member->second.np_id.handle.data,
                                 reinterpret_cast<const char*>(pkt.online_id_from),
                                 sizeof(pkt.online_id_from)) != 0))
        return;
    // A delayed packet cannot silently reopen a timed-out attempt. A new
    // local start or a newly admitted room member gets a fresh timer.
    const auto now = std::chrono::steady_clock::now();
    if (kind == Matching2HandshakeKind::PortReceipt) {
        const auto it = ctx->peers.find(member_id);
        if (friends && it != ctx->peers.end() && it->second.status == kMatching2ConnActive)
            HandlePortReceipt(*ctx, it->second, member->second.join_date, from_addr, from_port,
                              pkt.nonce, now);
        return;
    }
    if (kind == Matching2HandshakeKind::PortCheck) {
        const auto it = ctx->peers.find(member_id);
        if (!friends || !pkt.nonce || it == ctx->peers.end())
            return;
        auto& peer = it->second;
        const auto request = peer.checks.Challenge({from_addr, from_port});
        if (!request)
            return;
        if (peer.status == kMatching2ConnPending && !peer.handshake.Expired(now)) {
            peer.rebind.receipt_until = peer.handshake.deadline;
            SendMatching2Handshake(*ctx, room_id, member_id, Matching2HandshakeKind::CheckAck,
                                   pkt.nonce, from_addr, from_port);
        } else if (peer.status == kMatching2ConnActive && now < peer.rebind.receipt_until &&
                   peer.addr == from_addr && peer.port == from_port) {
            // A probe can cross a lost receipt. Repeat the receipt once to
            // the confirmed peer, never answer as a pending player.
            peer.rebind.receipt_until = {};
            SendMatching2Handshake(*ctx, room_id, member_id, Matching2HandshakeKind::PortReceipt,
                                   request, from_addr, from_port);
        }
        return;
    }
    PeerInfo& peer = ctx->peers[member_id];
    if (friends && peer.status == kMatching2ConnActive && peer.handoff.nonce &&
        kind == Matching2HandshakeKind::CheckAck && pkt.nonce == peer.handoff.nonce &&
        peer.handoff.target == HandshakeTarget{from_addr, from_port}) {
        Friends::NoteAlternateGuest(room_id, member_id, member->second.join_date, from_addr, from_port);
        peer.handoff.nonce = 0;
        // A single probe may satisfy both guest verification and recovery.
        if (peer.rebind.challenge != pkt.nonce)
            return;
    }
    if (friends && peer.status == kMatching2ConnActive &&
        (from_addr != peer.addr || from_port != peer.port)) {
        HandleAlternatePort(*ctx, peer, member->second.join_date, kind, from_addr, from_port,
                            pkt.nonce, now);
        return;
    }
    if (peer.handshake_timed_out ||
        (peer.status == kMatching2ConnPending && peer.handshake.Expired(now)) ||
        (kind == Matching2HandshakeKind::CheckAck && pkt.nonce && pkt.nonce != peer.nonce &&
         (!friends || peer.status != kMatching2ConnPending)))
        return;
    if (friends && kind == Matching2HandshakeKind::Check && pkt.nonce) {
        auto& retry = peer.rebind;
        if (peer.status != kMatching2ConnActive) {
            retry.addr = from_addr;
            retry.port = from_port;
            retry.request = pkt.nonce;
        } else if (!retry.request && now < retry.until) {
            // The first check can arrive just after our own ACK.
            retry.request = pkt.nonce;
        } else if (retry.phase == PeerInfo::PortPhase::Original && retry.candidate &&
                   pkt.nonce == retry.request) {
            // The same attempt is retrying on the pinned port again. Retire only
            // the outstanding proof. If our ACK is lost, another port can still
            // prove itself with a fresh challenge before the original deadline.
            retry.candidate = 0;
            retry.challenge = 0;
        }
    }
    if (friends && peer.status != kMatching2ConnActive) {
        if (!peer.nonce)
            peer.nonce = HandshakeNonce(*ctx, member_id, now);
        peer.handshake.Start(now);
        peer.status = kMatching2ConnPending;
        const auto reply = [&](Matching2HandshakeKind type, u64 nonce) {
            SendMatching2Handshake(*ctx, room_id, member_id, type, nonce, from_addr, from_port);
        };
        if (!ConfirmFriendsHandshake(kind, pkt.nonce, peer.nonce, peer.checks,
                                     {from_addr, from_port}, reply))
            return;
        if (now < peer.rebind.receipt_until) {
            // A queued ACK can overtake a retry or its port challenge.
            // Report the winning route even if the retry was lost.
            reply(Matching2HandshakeKind::PortReceipt, pkt.nonce);
        }
    }
    peer.member_id = member_id;
    // The UDP source endpoint is what this peer's NAT actually exposed to us.
    // Prefer it over the self-reported mapping, because a NAT can translate
    // the sender's local UDP port.
    peer.addr = from_addr != 0 ? from_addr : pkt.mapped_addr;
    peer.port = from_port != 0 ? from_port : pkt.mapped_port;
    if (peer.status != kMatching2ConnActive) {
        peer.handshake.Start(now);
        peer.status = kMatching2ConnPending;
    }
    SetNpOnlineId(peer.online_id,
                  std::string_view(reinterpret_cast<const char*>(pkt.online_id_from),
                                   ORBIS_NP_ONLINEID_MAX_LENGTH));

    switch (kind) {
    case Matching2HandshakeKind::Offer:
        SendMatching2Handshake(*ctx, room_id, member_id, Matching2HandshakeKind::Accept, 0);
        break;
    case Matching2HandshakeKind::Accept:
        SendMatching2Handshake(*ctx, room_id, member_id, Matching2HandshakeKind::Check, peer.nonce);
        break;
    case Matching2HandshakeKind::Check:
        SendMatching2Handshake(*ctx, room_id, member_id, Matching2HandshakeKind::CheckAck,
                               pkt.nonce);
        MarkMatching2PeerActive(*ctx, room_id, member_id, member->second.join_date);
        break;
    case Matching2HandshakeKind::CheckAck:
        if (peer.last_check_send.time_since_epoch().count() != 0) {
            const auto rtt = std::chrono::duration_cast<std::chrono::microseconds>(
                now - peer.last_check_send);
            peer.ping_us = static_cast<u32>(std::min<u64>(
                static_cast<u64>(std::max<s64>(0, rtt.count())), std::numeric_limits<u32>::max()));
            peer.last_check_send = {};
        }
        MarkMatching2PeerActive(*ctx, room_id, member_id, member->second.join_date);
        break;
    default:
        break;
    }
}

// Return the port we checked so a guest handoff can share this packet.
// The normal join never enters recovery or waits for these checks.
static u16 TickPortRecovery(ContextObject& ctx, PeerInfo& peer, HandshakeTimer::Time now) {
    auto& retry = peer.rebind;
    if (now >= retry.until || peer.status != kMatching2ConnActive) {
        retry = {};
        return 0;
    }
    u16 port = 0;
    if (retry.verification_retries && peer.handshake.RetryDue(now)) {
        --retry.verification_retries;
        peer.handshake.last_send = now;
        port = retry.candidate;
    } else if (retry.phase == PeerInfo::PortPhase::Moved && !retry.challenge &&
               peer.handshake.RetryDue(now)) {
        retry.challenge = HandshakeNonce(ctx, peer.member_id, now);
        port = retry.port;
    }
    if (port && SendMatching2Handshake(ctx, ctx.room_id, peer.member_id,
                                       Matching2HandshakeKind::Check, retry.challenge,
                                       peer.addr, port))
        return port;
    return 0;
}

// Only fellow guests can have opposite winners. Keep the working room
// endpoint pinned while proving an alternate for pending game activation.
// A later roster can supply the candidate even after the first ACK.
void CheckGuestHandoff(ContextObject& ctx, const RoomCache& room, PeerInfo& peer,
                       HandshakeTimer::Time now, u16 checked_port) {
    using namespace std::chrono_literals;
    constexpr std::array schedule{350ms, 1050ms, 2450ms, 5250ms, 10850ms, 21000ms};
    auto& attempt = peer.handoff;
    const auto revision = Friends::GuestRouteRevision();
    if (attempt.revision != revision) {
        attempt.started = now;
        attempt.step = 0;
        attempt.revision = revision;
    }
    if (attempt.started == HandshakeTimer::Time{})
        return;
    const auto age = now - attempt.started;
    if (age >= 30s) {
        attempt.started = {};
        attempt.nonce = 0;
        return;
    }
    if (attempt.step >= schedule.size() || age < schedule[attempt.step])
        return;
    ++attempt.step;
    const auto member = room.members.find(peer.member_id);
    if (member == room.members.end())
        return;
    const auto route = Friends::AlternateGuestRoute(ctx.room_id, peer.member_id,
                                                    member->second.join_date, attempt.step % 2 != 0);
    if (!route.port_nbo)
        return;
    const HandshakeTarget target{route.addr_nbo, route.port_nbo};
    if (checked_port && target == HandshakeTarget{peer.addr, checked_port}) {
        attempt.target = target;
        attempt.nonce = peer.rebind.challenge;
        return;
    }
    if (attempt.target != target || !attempt.nonce) {
        attempt.target = target;
        attempt.nonce = HandshakeNonce(ctx, peer.member_id, now);
    }
    SendMatching2Handshake(ctx, ctx.room_id, peer.member_id, Matching2HandshakeKind::Check,
                           attempt.nonce, target.addr, target.port);
}

void TickMatching2Peers(HandshakeTimer::Time now, bool should_stun_ping) {
    std::lock_guard room_lock(room_state_mutex);
    for (u32 id = 1; id <= ContextManager::kMaxContexts; ++id) {
        ContextObject* ctx =
            ContextManager::Instance().Get(static_cast<OrbisNpMatching2ContextId>(id));
        if (!ctx || !ctx->started) {
            continue;
        }
        if (should_stun_ping) {
            SendMatching2StunPing(*ctx);
        }
        if (ctx->room_id == 0) {
            continue;
        }
        auto room_it = ctx->room_cache.find(ctx->room_id);
        if (room_it == ctx->room_cache.end()) {
            continue;
        }
        for (auto& [member_id, peer] : ctx->peers) {
            u16 checked_port = 0;
            if (peer.rebind.phase != PeerInfo::PortPhase::Original)
                checked_port = TickPortRecovery(*ctx, peer, now);
            if (peer.status == kMatching2ConnActive && member_id > 1 && ctx->my_member_id > 1 &&
                Friends::Enabled())
                CheckGuestHandoff(*ctx, room_it->second, peer, now, checked_port);
            // Keep the Friends room alive over its established game connection when
            // discovery relays go offline. A verified check or ack renews the lease.
            if (should_stun_ping && peer.status == kMatching2ConnActive && Friends::Enabled() &&
                now - peer.handshake.last_send >= std::chrono::seconds(30)) {
                SendMatching2Handshake(*ctx, ctx->room_id, member_id,
                                       Matching2HandshakeKind::Check, peer.nonce);
            }
            if (peer.status != kMatching2ConnPending)
                continue;
            if (peer.handshake.Expired(now)) {
                peer.handshake_timed_out = true;
                peer.status = kMatching2ConnInactive;
                QueueMatching2SignalingEvent(*ctx, ctx->room_id, member_id,
                                             ORBIS_NP_MATCHING2_SIGNALING_EVENT_DEAD,
                                             ORBIS_NP_MATCHING2_SIGNALING_ERROR_TIMEOUT);
                continue;
            }
            if (peer.handshake.RetryDue(now)) {
                const bool friends = Friends::Enabled();
                if (friends && peer.checks.next)
                    peer.rebind.receipt_until = peer.handshake.deadline;
                const auto observed = friends ? peer.checks.RetryObserved({peer.addr, peer.port})
                                              : HandshakeTarget{};
                if (observed.port) {
                    SendMatching2Handshake(*ctx, ctx->room_id, member_id,
                                           Matching2HandshakeKind::Check, peer.nonce,
                                           observed.addr, observed.port);
                    peer.handshake.last_send = now;
                    continue;
                }
                if (friends && peer.addr) {
                    const auto name = OnlineIdToString(peer.online_id);
                    u32 addr = peer.addr;
                    if (const u16 port = Friends::RetryPort(name, addr, peer.port,
                                                           ++peer.route_attempt, 0)) {
                        peer.addr = addr;
                        peer.port = port;
                    }
                }
                const bool check = peer.checks.next != 0;
                SendMatching2Handshake(*ctx, ctx->room_id, member_id,
                                       check ? Matching2HandshakeKind::Check
                                             : Matching2HandshakeKind::Offer,
                                       check ? peer.nonce : 0);
            }
        }
    }
}

void DrainMatching2Packets() {
    // Process a three-player join burst without sleeping 5 ms between
    // packets. Bound each pass so retries and shutdown still get a turn.
    constexpr unsigned batch_limit = 8;
    for (unsigned n = 0; n < batch_limit && !g_matching2_stop.load(std::memory_order_relaxed); ++n) {
        Matching2HandshakePacket pkt{};
        u32 from_addr = 0;
        u16 from_port = 0;
        const int rc = Net::P2PMatching2RecvFrom(&pkt, sizeof(pkt), &from_addr, &from_port);
        if (rc <= 0)
            break;
        if (rc == sizeof(pkt))
            HandleMatching2HandshakePacket(from_addr, from_port, pkt);
    }
}

void Matching2HandshakeThreadMain() {
    auto last_stun_ping = std::chrono::steady_clock::time_point{};
    while (!g_matching2_stop.load(std::memory_order_relaxed)) {
        DrainMatching2Packets();
        if (g_matching2_stop.load(std::memory_order_relaxed))
            break;
        const auto now = std::chrono::steady_clock::now();
        const bool should_stun_ping = last_stun_ping.time_since_epoch().count() == 0 ||
                                      now - last_stun_ping >= kMatching2StunPingInterval;
        if (should_stun_ping) {
            RetryRoomOwnerLookups(now);
        }
        TickMatching2Peers(now, should_stun_ping);
        if (should_stun_ping) {
            last_stun_ping = now;
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

} // namespace

bool SendMatching2StunPing(const ContextObject& ctx) {
    if (!NpSignaling::Stubs::Matching2Enabled()) {
        return false;
    }
    if (!ctx.started || ctx.online_id.data[0] == '\0') {
        return false;
    }
    if (!NpSignaling::Stubs::EnsureTransport()) {
        return false;
    }

    const auto [server_addr, server_udp] = NpSignaling::Stubs::MmServerEndpoint();
    if (server_addr == 0 || server_udp == 0) {
        return false;
    }

    Matching2StunPing ping{};
    ping.cmd = 0x01;
    std::memcpy(ping.online_id, ctx.online_id.data, ORBIS_NP_ONLINEID_MAX_LENGTH);
    ping.local_ip = NpSignaling::Stubs::AdvertisedAddr();

    const int rc =
        NpSignaling::Stubs::SignalingSendTo(&ping, sizeof(ping), server_addr, server_udp);
    LOG_DEBUG(Lib_NpMatching2,
              "Matching2 STUN ping: ctx={} online_id='{}' server={:#x}:{} local_ip={:#x} rc={}",
              ctx.ctx_id, OnlineIdToString(ctx.online_id), server_addr,
              Libraries::Net::sceNetNtohs(server_udp), ping.local_ip, rc);
    return rc >= 0;
}

void QueueMatching2SignalingEvent(ContextObject& ctx, OrbisNpMatching2RoomId room_id,
                                  OrbisNpMatching2RoomMemberId member_id,
                                  OrbisNpMatching2Event event, s32 error_code) {
    PendingEvent ev{};
    ev.type = PendingEvent::SIGNALING_CB;
    ev.ctx_id = ctx.ctx_id;
    ev.fire_at = std::chrono::steady_clock::now();
    ev.room_id = room_id;
    ev.member_id = member_id;
    ev.sig_event = event;
    ev.error_code = error_code;
    ScheduleEvent(std::move(ev));
}

void StartMatching2PeerHandshake(ContextObject& ctx, OrbisNpMatching2RoomId room_id,
                                 OrbisNpMatching2RoomMemberId member_id) {
    auto room_it = ctx.room_cache.find(room_id);
    if (!ctx.started || room_it == ctx.room_cache.end() ||
        !ShouldConnectToPeer(room_it->second, ctx.my_member_id, member_id)) {
        return;
    }
    auto member_it = room_it->second.members.find(member_id);
    if (member_it == room_it->second.members.end()) {
        return;
    }

    Net::EnsureP2PTransport();

    PeerInfo& peer = ctx.peers[member_id];
    peer.member_id = member_id;
    if (peer.status == kMatching2ConnActive || peer.status == kMatching2ConnPending)
        return;
    if (peer.handshake_timed_out) {
        peer.handshake = {};
        peer.handshake_timed_out = false;
        peer.nonce = 0;
        peer.last_check_send = {};
    }
    peer.route_attempt = 0;
    peer.checks = {};
    peer.rebind = {};
    peer.lookup_id = 0;
    peer.lookup_until = {};
    peer.handoff = {};
    const auto now = std::chrono::steady_clock::now();
    peer.handshake.Start(now);
    peer.handshake.last_send = now;
    if (peer.nonce == 0)
        peer.nonce = HandshakeNonce(ctx, member_id, now);
    peer.status = kMatching2ConnPending;
    SendMatching2Handshake(ctx, room_id, member_id, Matching2HandshakeKind::Offer, 0);
}

void StartMatching2SignalingForRoomPeers(ContextObject& ctx, OrbisNpMatching2RoomId room_id) {
    const auto room_it = ctx.room_cache.find(room_id);
    if (room_it == ctx.room_cache.end()) {
        return;
    }
    for (const auto& [member_id, member] : room_it->second.members) {
        StartMatching2PeerHandshake(ctx, room_id, member_id);
    }
}

void QueueMatching2DeadForRoomPeers(ContextObject& ctx, OrbisNpMatching2RoomId room_id,
                                    s32 error_code) {
    auto room_it = ctx.room_cache.find(room_id);
    if (room_it == ctx.room_cache.end()) {
        return;
    }

    for (const auto& [member_id, member] : room_it->second.members) {
        if (member_id == 0 || member_id == ctx.my_member_id) {
            continue;
        }

        auto peer_it = ctx.peers.find(member_id);
        if (peer_it != ctx.peers.end()) {
            peer_it->second.status = kMatching2ConnInactive;
            peer_it->second.handshake = {};
            peer_it->second.checks = {};
            peer_it->second.rebind = {};
            peer_it->second.lookup_id = 0;
            peer_it->second.handoff = {};
            peer_it->second.nonce = 0;
            peer_it->second.last_check_send = {};
        }

        QueueMatching2SignalingEvent(ctx, room_id, member_id,
                                     ORBIS_NP_MATCHING2_SIGNALING_EVENT_DEAD, error_code);
        LOG_INFO(Lib_NpMatching2, "Matching2 signaling dead: ctx={} room={} member={} reason={:#x}",
                 ctx.ctx_id, room_id, member_id, static_cast<u32>(error_code));
    }
}

void StartMatching2HandshakeThread() {
    std::lock_guard lock(g_matching2_thread_mutex);
    if (g_matching2_thread.joinable()) {
        return;
    }
    g_matching2_stop.store(false, std::memory_order_relaxed);
    g_matching2_thread = std::thread(Matching2HandshakeThreadMain);
}

void StopMatching2HandshakeThread() {
    // Only start/stop take this lock. Serialize access to the thread object
    // through join, without holding the room or matchmaking state locks.
    std::lock_guard lock(g_matching2_thread_mutex);
    g_matching2_stop.store(true, std::memory_order_relaxed);
    if (g_matching2_thread.joinable()) {
        g_matching2_thread.join();
    }
}

u32 GetRoomPingUs(const ContextObject& ctx, OrbisNpMatching2RoomId roomId) {
    const auto room_it = ctx.room_cache.find(roomId);
    if (room_it == ctx.room_cache.end()) {
        return 0;
    }

    u64 total_ping = 0;
    u32 ping_count = 0;
    for (const auto& [member_id, member] : room_it->second.members) {
        if (member_id == ctx.my_member_id) {
            continue;
        }
        const auto peer_it = ctx.peers.find(member_id);
        if (peer_it == ctx.peers.end() || peer_it->second.ping_us == 0) {
            continue;
        }
        total_ping += peer_it->second.ping_us;
        ++ping_count;
    }

    return ping_count == 0 ? 0 : static_cast<u32>(total_ping / ping_count);
}

void* BuildSignalingGetPingInfoPayload(ContextObject& ctx, OrbisNpMatching2RoomId roomId) {
    CallbackPayload& p =
        ctx.request_payload_override ? *ctx.request_payload_override : ctx.request_payload;
    p.Reset();

    const auto room_it = ctx.room_cache.find(roomId);
    p.ping_info_response = std::make_unique<OrbisNpMatching2SignalingGetPingInfoResponse>();
    auto& out = *p.ping_info_response;
    out = {};
    if (room_it != ctx.room_cache.end()) {
        out.serverId = room_it->second.server_id;
        out.worldId = room_it->second.world_id;
        out.roomId = room_it->second.room_id;
    } else {
        out.serverId = ctx.server_id;
        out.worldId = ctx.world_id;
        out.roomId = roomId;
    }
    out.rtt = GetRoomPingUs(ctx, roomId);

    p.request_data = p.ping_info_response.get();
    return p.request_data;
}

s32 FillMatching2ConnectionInfo(const ContextObject& ctx, OrbisNpMatching2RoomId roomId,
                                OrbisNpMatching2RoomMemberId memberId, u32 infoType, void* connInfo,
                                bool a_variant) {
    if (!connInfo) {
        LOG_ERROR(Lib_NpMatching2, "connInfo null");
        return ORBIS_NP_MATCHING2_ERROR_INVALID_ARGUMENT;
    }

    const auto room_it = ctx.room_cache.find(roomId);
    if (room_it == ctx.room_cache.end()) {
        LOG_INFO(Lib_NpMatching2, "room={} not cached for connection info", roomId);
        if (a_variant) {
            *static_cast<OrbisNpMatching2SignalingConnectionInfoA*>(connInfo) = {};
        } else {
            *static_cast<OrbisNpMatching2SignalingConnectionInfo*>(connInfo) = {};
        }
        return ORBIS_OK;
    }

    const auto member_it = room_it->second.members.find(memberId);
    const MemberCache* member =
        member_it != room_it->second.members.end() ? &member_it->second : nullptr;
    const auto peer_it = ctx.peers.find(memberId);
    const PeerInfo* peer = peer_it != ctx.peers.end() ? &peer_it->second : nullptr;

    if (a_variant) {
        auto* out = static_cast<OrbisNpMatching2SignalingConnectionInfoA*>(connInfo);
        *out = {};
        switch (infoType) {
        case ORBIS_NP_MATCHING2_SIGNALING_CONN_INFO_RTT:
            out->rtt = peer ? peer->ping_us : 0;
            break;
        case ORBIS_NP_MATCHING2_SIGNALING_CONN_INFO_BANDWIDTH:
            out->bandwidth = 0;
            break;
        case ORBIS_NP_MATCHING2_SIGNALING_CONN_INFO_PEER_ADDR:
        case ORBIS_NP_MATCHING2_SIGNALING_CONN_INFO_MAPPED_ADDR:
            if (peer) {
                out->address.addr = peer->addr;
                out->address.port = peer->port;
            } else if (member) {
                out->address.addr = member->addr;
                out->address.port = member->port;
            }
            break;
        case ORBIS_NP_MATCHING2_SIGNALING_CONN_INFO_PACKET_LOSS:
            out->packetLoss = 0;
            break;
        case ORBIS_NP_MATCHING2_SIGNALING_CONN_INFO_PEER_ADDRESS_A:
            if (member) {
                out->peerAddrA.accountId = member->account_id;
                out->peerAddrA.platform = member->platform;
            }
            break;
        default:
            LOG_WARNING(Lib_NpMatching2, "unsupported connection info A type={}", infoType);
            return ORBIS_NP_MATCHING2_SIGNALING_ERROR_INVALID_ARGUMENT;
        }
    } else {
        auto* out = static_cast<OrbisNpMatching2SignalingConnectionInfo*>(connInfo);
        *out = {};
        switch (infoType) {
        case ORBIS_NP_MATCHING2_SIGNALING_CONN_INFO_RTT:
            out->rtt = peer ? peer->ping_us : 0;
            break;
        case ORBIS_NP_MATCHING2_SIGNALING_CONN_INFO_BANDWIDTH:
            out->bandwidth = 0;
            break;
        case ORBIS_NP_MATCHING2_SIGNALING_CONN_INFO_PEER_NP_ID:
        case ORBIS_NP_MATCHING2_SIGNALING_CONN_INFO_PEER_NPID:
            if (member) {
                out->npId = member->np_id;
            }
            break;
        case ORBIS_NP_MATCHING2_SIGNALING_CONN_INFO_PEER_ADDR:
        case ORBIS_NP_MATCHING2_SIGNALING_CONN_INFO_MAPPED_ADDR:
            if (peer) {
                out->address.addr = peer->addr;
                out->address.port = peer->port;
            } else if (member) {
                out->address.addr = member->addr;
                out->address.port = member->port;
            }
            break;
        case ORBIS_NP_MATCHING2_SIGNALING_CONN_INFO_PACKET_LOSS:
            out->packetLoss = 0;
            break;
        default:
            LOG_WARNING(Lib_NpMatching2, "unsupported connection info type={}", infoType);
            return ORBIS_NP_MATCHING2_SIGNALING_ERROR_INVALID_ARGUMENT;
        }
    }

    LOG_INFO(Lib_NpMatching2, "connection info{}: ctx={} room={} member={} type={} rtt={}",
             a_variant ? "A" : "", ctx.ctx_id, roomId, memberId, infoType,
             peer ? peer->ping_us : 0);
    return ORBIS_OK;
}

} // namespace Libraries::Np::NpMatching2
