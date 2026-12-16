// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <atomic>

#include "core/libraries/np/np_signaling/np_signaling_stubs.h"

namespace Libraries::Np::NpSignaling::Stubs {

namespace {
constexpr TransportHooks EmptyHooks{};
std::atomic<const TransportHooks*> g_transport{&EmptyHooks};
std::atomic<PeerResolver> g_peer_resolver{};
std::atomic<bool> g_matching2_enabled{};
std::atomic<u64> g_server_endpoint{};
} // namespace

void SetTransportHooks(const TransportHooks* hooks) {
    g_transport.store(hooks ? hooks : &EmptyHooks);
}

int SignalingSendTo(const void* data, u32 len, u32 dest_addr, u16 dest_port) {
    const auto& hooks = *g_transport.load();
    return hooks.signaling_send ? hooks.signaling_send(data, len, dest_addr, dest_port) : -1;
}

int SignalingRecvFrom(void* buf, u32 len, u32* from_addr, u16* from_port) {
    const auto& hooks = *g_transport.load();
    return hooks.signaling_recv ? hooks.signaling_recv(buf, len, from_addr, from_port) : -1;
}

int ControlSendTo(const void* data, u32 len, u32 dest_addr, u16 dest_port) {
    const auto& hooks = *g_transport.load();
    return hooks.control_send ? hooks.control_send(data, len, dest_addr, dest_port) : -1;
}

int ControlRecvFrom(void* buf, u32 len, u32* from_addr, u16* from_port) {
    const auto& hooks = *g_transport.load();
    return hooks.control_recv ? hooks.control_recv(buf, len, from_addr, from_port) : -1;
}

bool TransportIsReady() {
    const auto& hooks = *g_transport.load();
    return hooks.transport_ready ? hooks.transport_ready() : false;
}

u16 ConfiguredPort() {
    const auto& hooks = *g_transport.load();
    return hooks.configured_port ? hooks.configured_port() : 0;
}

u32 AdvertisedAddr() {
    const auto& hooks = *g_transport.load();
    return hooks.advertised_addr ? hooks.advertised_addr() : 0;
}

bool EnsureTransport() {
    const auto& hooks = *g_transport.load();
    return hooks.ensure_transport ? hooks.ensure_transport() : (hooks.transport_ready && hooks.transport_ready());
}

void SetPeerResolver(PeerResolver fn) {
    g_peer_resolver = fn;
}

void SetMatching2Enabled(bool enabled) {
    g_matching2_enabled = enabled;
}

void SetMmServerEndpoint(u32 addr, u16 udp_port) {
    g_server_endpoint.store((static_cast<u64>(addr) << 16) | udp_port);
}

bool ResolvePeer(std::string_view online_id, u32* out_addr, u16* out_port, std::stop_token stop) {
    const auto resolve = g_peer_resolver.load();
    return resolve ? resolve(online_id, out_addr, out_port, stop) : false;
}

bool Matching2Enabled() {
    return g_matching2_enabled;
}

ServerEndpoint MmServerEndpoint() {
    const u64 value = g_server_endpoint.load();
    return {static_cast<u32>(value >> 16), static_cast<u16>(value)};
}

} // namespace Libraries::Np::NpSignaling::Stubs
