// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include "common/types.h"
#include "router_mapping.h"

#include <miniupnpc.h>
#include <upnpcommands.h>

namespace Libraries::Net {

class UPnPClient {
public:
    static UPnPClient& Instance();

    // Kick off async IGD discovery. Safe to call multiple times — only the first call has effect.
    void Start();
    void SetP2PFeaturesEnabled(bool enabled);

    // Block until discovery completes or timeout_ms elapses. Returns true if IGD was found.
    bool WaitReady(int timeout_ms);

    bool IsAvailable() const;

    // External IP in network byte order as reported by the IGD. 0 if not yet known.
    u32 GetExternalIp() const;

    // External IP as a dotted-decimal string. Empty if not yet known.
    std::string GetExternalIpString() const;

    // Called only on the friends mapping worker. Never request a permanent rule.
    Router::Lease MapGamePort(const Router::Request& request, const std::string& owner,
                              Router::Protocol& protocol, u16 previous);

private:
    UPnPClient() = default;
    ~UPnPClient();
    UPnPClient(const UPnPClient&) = delete;
    UPnPClient& operator=(const UPnPClient&) = delete;

    void DiscoverThread();

    std::atomic<bool> m_started{false};
    std::atomic<bool> m_p2p_features_enabled{true};
    std::atomic<bool> m_done{false};
    std::atomic<bool> m_available{false};
    bool m_discovery_denied{}; // published by m_done
    std::atomic<u32> m_external_ip_nbo{0};
    char m_external_ip_str[16]{};

    char m_lan_addr[64]{};
    UPNPUrls m_urls{};
    IGDdatas m_data{};

    std::mutex m_mutex;
    std::condition_variable m_cv;
    std::thread m_thread;
};

} // namespace Libraries::Net
