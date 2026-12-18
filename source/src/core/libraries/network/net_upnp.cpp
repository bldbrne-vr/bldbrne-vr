// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstring>
#include "common/logging/log.h"
#include "net_upnp.h"
#include "net_util.h"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#else
#include <arpa/inet.h>
#include <net/if.h>
#include <unistd.h>
#endif

namespace Libraries::Net {

UPnPClient& UPnPClient::Instance() {
    static UPnPClient instance;
    return instance;
}

UPnPClient::~UPnPClient() {
    if (m_thread.joinable())
        m_thread.join();
    if (m_available.load())
        FreeUPNPUrls(&m_urls);
}

void UPnPClient::Start() {
    if (!m_p2p_features_enabled.load()) {
        LOG_INFO(Lib_Net, "UPNP: skipped because Matching2 is disabled");
        return;
    }

    bool expected = false;
    if (!m_started.compare_exchange_strong(expected, true))
        return;
    LOG_INFO(Lib_Net, "UPNP: starting discovery thread");
    m_thread = std::thread([this] {
        DiscoverThread();
        {
            std::lock_guard lock(m_mutex);
            m_done = true;
        }
        m_cv.notify_all();
    });
}

void UPnPClient::SetP2PFeaturesEnabled(bool enabled) {
    m_p2p_features_enabled.store(enabled);
}

bool UPnPClient::WaitReady(int timeout_ms) {
    std::unique_lock lock(m_mutex);
    m_cv.wait_for(lock, std::chrono::milliseconds(timeout_ms), [this] { return m_done.load(); });
    return m_available.load();
}

bool UPnPClient::IsAvailable() const {
    return m_available.load();
}

u32 UPnPClient::GetExternalIp() const {
    return m_external_ip_nbo.load();
}

std::string UPnPClient::GetExternalIpString() const {
    return m_available.load() ? std::string(m_external_ip_str) : std::string{};
}

void UPnPClient::DiscoverThread() {
    int error = 0;
    UPNPDev* devlist = upnpDiscover(2000, nullptr, nullptr, UPNP_LOCAL_PORT_ANY, 0, 2, &error);

    if (!devlist) {
        LOG_INFO(Lib_Net, "UPNP: no IGD found (error={})", error);
        return;
    }

    char wan_addr[40]{};
    const int ret = UPNP_GetValidIGD(devlist, &m_urls, &m_data, m_lan_addr, sizeof(m_lan_addr),
                                     wan_addr, sizeof(wan_addr));
    freeUPNPDevlist(devlist);

    if (ret != 1) {
        if (ret > 0)
            FreeUPNPUrls(&m_urls);
        LOG_INFO(Lib_Net, "UPNP: no valid IGD (ret={})", ret);
        return;
    }

    char external_ip[40]{};
    const int status = UPNP_GetExternalIPAddress(m_urls.controlURL, m_data.first.servicetype, external_ip);
    if (status != UPNPCOMMAND_SUCCESS) {
        m_discovery_denied = status == 606;
        LOG_WARNING(Lib_Net, "UPNP: IGD found but failed to get external IP");
        FreeUPNPUrls(&m_urls);
        return;
    }

    u32 ip_nbo = 0;
    inet_pton(AF_INET, external_ip, &ip_nbo);
    m_external_ip_nbo.store(ip_nbo);
    std::strncpy(m_external_ip_str, external_ip, sizeof(m_external_ip_str) - 1);
    m_available = true;

    LOG_INFO(Lib_Net, "UPNP: IGD found - external IP={} lan={} (port mapping available)",
             external_ip, m_lan_addr);
}

namespace {

bool GameGateway(const Router::Request& request, Router::Ip& gateway) {
#ifdef _WIN32
    // Match the route to the responding STUN server, including VPN split
    // routes. Do not fall back to the first adapter if that route changed.
    SOCKADDR_INET target{}, source{};
    target.Ipv4.sin_family = AF_INET;
    target.Ipv4.sin_addr.s_addr = request.stun_addr;
    DWORD index{};
    MIB_IPFORWARD_ROW2 route{};
    if (!request.stun_addr ||
        GetBestInterfaceEx(reinterpret_cast<sockaddr*>(&target.Ipv4), &index) != NO_ERROR ||
        !index || GetBestRoute2(nullptr, index, nullptr, &target, 0, &route, &source) != NO_ERROR ||
        route.InterfaceIndex != index || source.si_family != AF_INET ||
        route.NextHop.si_family != AF_INET) {
        return false;
    }
    Router::Ip local{};
    std::memcpy(local.data(), &source.Ipv4.sin_addr, local.size());
    std::memcpy(gateway.data(), &route.NextHop.Ipv4.sin_addr, gateway.size());
    return Router::UsableGateway(request.lan, local, gateway);
#else
    NetUtil::NetUtilInternal network;
    return network.RetrieveDefaultGateway() &&
           inet_pton(AF_INET, network.GetDefaultGateway().c_str(), gateway.data()) == 1 &&
           Router::Private(gateway) && gateway != request.lan;
#endif
}

// A temporary connected socket accepts replies only from the local gateway.
// This socket talks to the router. Only the game's bound UDP port is mapped.
Router::Lease GatewayLease(const Router::Request& request, bool& pmp, u16 previous) {
    Router::Ip gateway{};
    if (!GameGateway(request, gateway)) {
        return {.failure = "no matching gateway for the game connection"};
    }
    const auto sock = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
#ifdef _WIN32
    if (sock == INVALID_SOCKET)
        return {.failure = "gateway socket unavailable"};
    const DWORD timeout = 1500;
#else
    if (sock < 0)
        return {.failure = "gateway socket unavailable"};
    const timeval timeout{1, 500000};
#endif
    sockaddr_in target{};
    target.sin_family = AF_INET;
    target.sin_port = htons(5351);
    std::memcpy(&target.sin_addr, gateway.data(), 4);
    sockaddr_in local{};
#ifdef _WIN32
    int size = sizeof(local);
#else
    socklen_t size = sizeof(local);
#endif
    Router::Lease lease{.failure = "gateway socket setup or source address mismatch"};
    if (::setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout),
                     sizeof(timeout)) == 0 &&
        ::connect(sock, reinterpret_cast<sockaddr*>(&target), sizeof(target)) == 0 &&
        ::getsockname(sock, reinterpret_cast<sockaddr*>(&local), &size) == 0 &&
        std::memcmp(&local.sin_addr, request.lan.data(), 4) == 0) {
        std::array<u8, Router::MaxPcpSize + 1> response{};
        std::string_view error;
        const auto exchange = [&](std::span<const u8> bytes) -> std::span<const u8> {
            bool timed_out = false;
            const auto once = [&]() -> std::span<const u8> {
                const int len = static_cast<int>(bytes.size());
                if (::send(sock, reinterpret_cast<const char*>(bytes.data()), len, 0) != len) {
                    error = "gateway send failed";
                    return {};
                }
                const auto n = ::recv(sock, reinterpret_cast<char*>(response.data()),
                                      static_cast<int>(response.size()), 0);
                if (n > 0)
                    return {response.data(), static_cast<size_t>(n)};
#ifdef _WIN32
                timed_out = n < 0 && WSAGetLastError() == WSAETIMEDOUT;
#else
                timed_out = n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK);
#endif
                if (!timed_out)
                    error = "gateway receive failed";
                return {};
            };
            if (bytes[0] == 2)
                return Router::InitialMap(once, previous != 0, timed_out);
            return once();
        };
        lease = Router::MapGateway(request, exchange, pmp, previous);
        if (!error.empty())
            lease = {.failure = error};
    }
#ifdef _WIN32
    ::closesocket(sock);
#else
    ::close(sock);
#endif
    return lease;
}

} // namespace

Router::Lease UPnPClient::MapGamePort(const Router::Request& request, const std::string& owner,
                                     Router::Protocol& protocol, u16 previous) {
    if (!m_p2p_features_enabled.load() || !m_done.load() || owner.empty() ||
        !Router::PublicCandidate(request.pub) || request.port < 1024 || !Router::Private(request.lan)) {
        return {.failure = "mapping unavailable or ineligible local endpoint"};
    }
    if (m_discovery_denied)
        return {.failure = "router denied permission"};
    const auto gateway = [&] {
        bool pmp = protocol == Router::Protocol::NatPmp;
        auto result = GatewayLease(request, pmp, previous);
        protocol = pmp ? Router::Protocol::NatPmp : Router::Protocol::Pcp;
        return result;
    };
    if (protocol != Router::Protocol::Upnp || !m_available.load()) {
        return gateway();
    }
    Router::Ip lan{}, wan{};
    const auto url = m_urls.controlURL;
    const auto service = m_data.first.servicetype;
    if (!url || inet_pton(AF_INET, m_lan_addr, lan.data()) != 1) {
        return {.failure = "missing UPnP control endpoint"};
    }
    if (lan != request.lan) {
#ifdef _WIN32
        // Discovery found another interface's UPnP device. No request was
        // made there. Only a new lease can try the game's own gateway.
        if (!previous)
            return gateway();
#endif
        return {.failure = "UPnP device belongs to a different adapter"};
    }
    char external[40]{};
    const int status = UPNP_GetExternalIPAddress(url, service, external);
    if (status == UPNPCOMMAND_HTTP_ERROR)
        return {.no_reply = true};
    if (status == 606)
        return {.failure = "router denied permission"};
    if (status != UPNPCOMMAND_SUCCESS || inet_pton(AF_INET, external, wan.data()) != 1)
        return {.failure = "cannot verify the router's public address"};
    if (wan != request.pub)
        return {.failure = "router and STUN report different public addresses"};
    const auto port = std::to_string(request.port);
    bool created = false;
    bool missing = false;
    int add_result = 0;
    bool no_reply = false;
    bool denied = false;
    int query_result = 0;
    bool invalid_duration = false;
    const auto query = [&]() -> Router::Mapping {
        char client[16]{}, internal[6]{}, description[80]{}, enabled[4]{}, duration[16]{};
        const int rc = UPNP_GetSpecificPortMappingEntry(url, service, port.c_str(), "UDP", nullptr,
                                                       client, internal, description, enabled, duration);
        no_reply = rc == UPNPCOMMAND_HTTP_ERROR;
        query_result = rc;
        denied = rc == 606;
        missing = rc == 714;
        if (missing)
            return {Router::Entry::Missing};
        if (rc != UPNPCOMMAND_SUCCESS)
            return {};
        if (std::strcmp(client, m_lan_addr) || internal != port || description != owner ||
            std::strcmp(enabled, "1")) {
            return {Router::Entry::Other};
        }
        u32 seconds{};
        const auto end = duration + std::strlen(duration);
        const auto parsed = std::from_chars(duration, end, seconds);
        if (parsed.ec != std::errc{} || parsed.ptr != end)
            return {Router::Entry::Other};
        if (!seconds || seconds > Router::Lifetime) {
            invalid_duration = true;
            // Some devices silently substitute a permanent rule. Only undo an
            // add we just verified by LAN address, port and random owner tag.
            if (created)
                UPNP_DeletePortMapping(url, service, port.c_str(), "UDP", nullptr);
            return {Router::Entry::Other};
        }
        return {Router::Entry::Owned, seconds};
    };
    const auto add = [&](u32 seconds) {
        const int rc = UPNP_AddPortMapping(url, service, port.c_str(), port.c_str(), m_lan_addr,
                                           owner.c_str(), "UDP", nullptr, std::to_string(seconds).c_str());
        no_reply = rc == UPNPCOMMAND_HTTP_ERROR;
        add_result = rc;
        created = rc == UPNPCOMMAND_SUCCESS;
        return created;
    };
    auto lease = Router::MapUpnp(request.port, query, add);
    if (Router::CanTryGateway(add_result, missing, previous)) {
        return gateway();
    }
    if (denied || add_result == 606)
        return {.failure = "router denied permission"};
    if (add_result == 718)
        return {.failure = "port already in use"};
    lease.no_reply = no_reply;
    if (invalid_duration)
        lease.failure = "UPnP permanent or excessive lease";
    lease.result = add_result ? add_result : query_result;
    return lease;
}

} // namespace Libraries::Net
