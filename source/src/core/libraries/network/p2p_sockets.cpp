// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-FileCopyrightText: 2026 Wozzardman (shadp2p)
// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <ctime>
#include <string>
#include <string_view>
#include <deque>
#include <limits>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

#ifdef __linux__
#include <sys/eventfd.h>
#endif

// clang-format off
#include "sockets.h"
// clang-format on
#include "common/assert.h"
#include "common/logging/log.h"
#include "common/render_diagnostic.h"
#include "common/singleton.h"
#include "core/libraries/kernel/kernel.h"
#include "core/libraries/network/net_util.h"
#include "coop_trace.h"
#include "direct_route.h"
#ifdef BBVR_UDP_RELAY
#include "udp_relay_game.h"
#endif
#ifdef BBVR_LOCAL_RELAY_TEST
#include "udp_relay_loopback.h"
#endif
#include "p2p_receive_stats.h"
#include "net.h"
#include "net_error.h"

namespace Libraries::Net {

namespace {
std::FILE* PacketLogFile() {
    static std::FILE* const file = [] () -> std::FILE* {
        const char* path = std::getenv("BBVR_PACKET_LOG");
        return path != nullptr && *path != 0 ? std::fopen(path, "ab") : nullptr;
    }();
    return file;
}
std::mutex g_packet_log_mutex;
std::string PacketStamp() {
    using namespace std::chrono;
    const auto now = system_clock::now();
    const auto secs = system_clock::to_time_t(now);
    std::tm utc{};
#ifdef _WIN32
    gmtime_s(&utc, &secs);
#else
    gmtime_r(&secs, &utc);
#endif
    char out[32]{};
    std::snprintf(out, sizeof(out), "%02d:%02d:%02d.%03d", utc.tm_hour, utc.tm_min, utc.tm_sec,
                  static_cast<int>(duration_cast<milliseconds>(now.time_since_epoch()).count() % 1000));
    return out;
}
void PacketLogDatagram(const char* dir, u32 addr_nbo, u16 port_nbo, const u8* data, size_t n) {
    std::FILE* const file = PacketLogFile();
    if (file == nullptr) {
        return;
    }
    const auto* a = reinterpret_cast<const u8*>(&addr_nbo);
    std::string line = fmt::format("{} UDP {} {}.{}.{}.{}:{} len={} ", PacketStamp(), dir, a[0], a[1], a[2], a[3],
                                   static_cast<u16>((port_nbo >> 8) | (port_nbo << 8)), n);
    const bool stun = n >= 20 && (data[0] & 0xC0) == 0 && data[4] == 0x21 && data[5] == 0x12 &&
                      data[6] == 0xA4 && data[7] == 0x42;
    if (stun) {
        line += fmt::format("stun type={:02x}{:02x} ", data[0], data[1]);
    } else if (n >= 4) {
        line += fmt::format("vport {} -> {} ", (data[0] << 8) | data[1], (data[2] << 8) | data[3]);
    }
    line += "hex=";
    static constexpr char Hex[] = "0123456789abcdef";
    for (size_t i = 0; i < n; ++i) {
        line += Hex[data[i] >> 4];
        line += Hex[data[i] & 15];
    }
    line += '\n';
    std::lock_guard lock(g_packet_log_mutex);
    std::fwrite(line.data(), 1, line.size(), file);
    std::fflush(file);
}
} // namespace

bool PacketLogOn() {
    return PacketLogFile() != nullptr;
}

void PacketLogLine(std::string_view tag, std::string_view text) {
    std::FILE* const file = PacketLogFile();
    if (file == nullptr) {
        return;
    }
    // (Internet addresses masked: players share this file. common/render_diagnostic.h.)
    const std::string line =
        fmt::format("{} {} {}\n", PacketStamp(), tag, Common::RenderDiagnostic::MaskAddresses(text));
    std::lock_guard lock(g_packet_log_mutex);
    std::fwrite(line.data(), 1, line.size(), file);
    std::fflush(file);
}

// TEST (VR_COOP_NET_LOG=1): what goes over the P2P link, every 5 s: the game's own packets and our
// side channel's, packets and bytes a second, the mean size, the longest gap between two of the
// game's sends and how random the bytes are (8.0 bits a byte: encrypted or packed already; lower:
// room for a compressor).
namespace {
struct NetStatRow {
    u64 count{0}, bytes{0};
    std::array<u64, 256> hist{};
    s64 last_ns{0}, max_gap_ns{0};
    u32 min_len{0xFFFFFFFFu}, max_len{0};
};
// TEST (VR_COOP_NET_LOSS=<percent>): that share of this copy's P2P sends is thrown away before it
// leaves (the game's own packets and our side channel's alike), as a poor link would lose them.
// TEST (VR_COOP_NET_CUT=<from s>,<for s>): every P2P send thrown away in that window, counted
// from this copy's start (a dropped connection, then back).
const s64 g_cut_base = std::chrono::duration_cast<std::chrono::nanoseconds>(
                           std::chrono::steady_clock::now().time_since_epoch()).count();
bool NetTestCut() {
    static const std::pair<s64, s64> cut = [] {
        double from = 0, length = 0;
        const char* v = std::getenv("VR_COOP_NET_CUT");
        if (v == nullptr || std::sscanf(v, "%lf,%lf", &from, &length) != 2 || length <= 0) {
            return std::pair<s64, s64>{0, 0};
        }
        return std::pair<s64, s64>{static_cast<s64>(from * 1e9), static_cast<s64>((from + length) * 1e9)};
    }();
    if (cut.second == 0) {
        return false;
    }
    const s64 now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now().time_since_epoch()).count();
    const s64 first = g_cut_base;
    static std::atomic<int> told{0};
    const bool in = now - first >= cut.first && now - first < cut.second;
    const int phase = in ? 1 : (now - first >= cut.second ? 2 : 0);
    if (phase != 0 && told.exchange(phase) != phase) {
        LOG_INFO(Lib_Net, "TEST: the P2P link is {}", phase == 1 ? "cut" : "back");
    }
    return in;
}

// TEST (VR_COOP_DIRECT_CUT=<from s>,<for s>): only what this copy sends straight to another
// player is thrown away in that window, counted from this copy's start. What goes to the UDP
// relay, the Friends messages and STUN go on: a direct path that is blocked while the internet
// works (set on both copies: nothing passes either way).
bool NetTestDirectCut() {
    static const std::pair<s64, s64> cut = [] {
        double from = 0, length = 0;
        const char* v = std::getenv("VR_COOP_DIRECT_CUT");
        if (v == nullptr || std::sscanf(v, "%lf,%lf", &from, &length) != 2 || length <= 0) {
            return std::pair<s64, s64>{0, 0};
        }
        return std::pair<s64, s64>{static_cast<s64>(from * 1e9), static_cast<s64>((from + length) * 1e9)};
    }();
    if (cut.second == 0) {
        return false;
    }
    const s64 at = std::chrono::duration_cast<std::chrono::nanoseconds>(
                       std::chrono::steady_clock::now().time_since_epoch()).count() - g_cut_base;
    static std::atomic<int> told{0};
    const bool in = at >= cut.first && at < cut.second;
    const int phase = in ? 1 : (at >= cut.second ? 2 : 0);
    if (phase != 0 && told.exchange(phase) != phase) {
        LOG_INFO(Lib_Net, "TEST: the direct path is {}", phase == 1 ? "cut" : "back");
    }
    return in;
}

bool NetTestLose() {
    if (NetTestCut()) {
        return true;
    }
    static const int percent = [] {
        const char* v = std::getenv("VR_COOP_NET_LOSS");
        return v != nullptr ? std::clamp(std::atoi(v), 0, 90) : 0;
    }();
    if (percent == 0) {
        return false;
    }
    static std::atomic<u32> state{0x9E3779B9u};
    u32 x = state.load(std::memory_order_relaxed);
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    state.store(x, std::memory_order_relaxed);
    return static_cast<int>(x % 100u) < percent;
}

void NetStat(int row, const void* data, size_t len) {
    static const bool on = std::getenv("VR_COOP_NET_LOG") != nullptr;
    if (!on) {
        return;
    }
    static std::mutex mutex;
    static std::array<NetStatRow, 3> rows{}; // game TX, game RX, side TX
    static s64 since_ns = 0;
    const s64 now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now().time_since_epoch()).count();
    std::lock_guard lock(mutex);
    NetStatRow& r = rows[static_cast<size_t>(row)];
    ++r.count;
    r.bytes += len;
    r.min_len = std::min<u32>(r.min_len, static_cast<u32>(len));
    r.max_len = std::max<u32>(r.max_len, static_cast<u32>(len));
    if (r.last_ns != 0) {
        r.max_gap_ns = std::max(r.max_gap_ns, now - r.last_ns);
    }
    r.last_ns = now;
    const auto* b = static_cast<const u8*>(data);
    for (size_t k = 0; b != nullptr && k < len; ++k) {
        ++r.hist[b[k]];
    }
    if (since_ns == 0) {
        since_ns = now;
    }
    if (now - since_ns < 5'000'000'000) {
        return;
    }
    const double s = static_cast<double>(now - since_ns) * 1e-9;
    static const char* const names[3] = {"game TX", "game RX", "side TX"};
    std::string text;
    for (size_t i = 0; i < rows.size(); ++i) {
        NetStatRow& x = rows[i];
        double entropy = 0.0;
        for (const u64 h : x.hist) {
            if (h != 0 && x.bytes != 0) {
                const double pr = static_cast<double>(h) / static_cast<double>(x.bytes);
                entropy -= pr * std::log2(pr);
            }
        }
        text += fmt::format(" | {}: {:.1f} pkt/s {:.0f} B/s mean {:.0f} B ({}..{}), gap max {:.0f} ms, {:.2f} bits/byte",
                            names[i], static_cast<double>(x.count) / s, static_cast<double>(x.bytes) / s,
                            x.count != 0 ? static_cast<double>(x.bytes) / static_cast<double>(x.count) : 0.0,
                            x.count != 0 ? x.min_len : 0, x.max_len, static_cast<double>(x.max_gap_ns) * 1e-6, entropy);
        x = {};
    }
    since_ns = now;
    LOG_INFO(Core, "VR coop NET:{}", text);
}
} // namespace

namespace {

constexpr u16 kSignalingVPortNbo = 0xffff;
constexpr size_t kVPortHeaderSize = 4;
// (BB-VR co-op) A vport of our own beside the game's: frames to it carry the VR player's head
// and hands. A build without it has no socket on it and drops them (ReceiveMain).
constexpr u16 kSideVPortNbo = 0x57bb; // 0xBB57 in network order
// (BB-VR co-op, TRIAL) The game's own frames between two copies of this build, each sent twice
// under one id and taken once (measured 2026-12-09: with a quarter of the packets lost the game's
// summon never completed; its own traffic has no spare copies). Payload: id u16, the frame's
// source and destination vports, then the game's bytes. Only to a peer that has sent a side frame
// (a build that knows this port). On by default; VR_COOP_NET_DOUBLE=0 switches it off.
constexpr u16 kDoubleVPortNbo = 0x58bb; // 0xBB58 in network order
constexpr size_t kDoubleHeaderSize = 6;
constexpr s64 kSidePeerNs = 3'000'000'000;
constexpr size_t kMaxUdpPayload = 65507;
constexpr size_t kMaxP2PPayload = kMaxUdpPayload - kVPortHeaderSize;

#ifdef _WIN32
constexpr net_socket kInvalidSocket = INVALID_SOCKET;
#else
constexpr net_socket kInvalidSocket = -1;
#endif

enum class InternalChannel {
    Signaling,
    Control,
    Matching2,
};

struct QueuedPacket {
    u32 source_addr{};
    u16 source_port{};
    std::vector<u8> payload;
};

int FailWith(int error) {
    *Libraries::Kernel::__Error() = error;
    return -1;
}

bool IsValidSocket(net_socket socket) {
    return socket != kInvalidSocket;
}

int LastSocketError() {
#ifdef _WIN32
    return WSAGetLastError();
#else
    return errno;
#endif
}

bool IsRetryableSocketError(int error) {
#ifdef _WIN32
    return error == WSAEWOULDBLOCK || error == WSAEINTR;
#else
    return error == EAGAIN || error == EWOULDBLOCK || error == EINTR;
#endif
}

// Wake on a datagram instead of making it wait out a sleep. Bound the idle wait for
// relay timers, a newly opened IPv6 socket and shutdown. Both handles outlive the reader.
void WaitForDatagram(net_socket host, net_socket v6) {
#ifdef _WIN32
    fd_set readers;
    FD_ZERO(&readers);
    FD_SET(host, &readers);
    if (IsValidSocket(v6)) {
        FD_SET(v6, &readers);
    }
    timeval timeout{0, 8'000};
    if (::select(0, &readers, nullptr, nullptr, &timeout) >= 0) {
        return;
    }
#endif
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
}

void CloseSocket(net_socket& socket) {
    if (!IsValidSocket(socket)) {
        return;
    }
#ifdef _WIN32
    ::closesocket(socket);
#else
    ::close(socket);
#endif
    socket = kInvalidSocket;
}

bool SetSocketNonBlocking(net_socket socket) {
#ifdef _WIN32
    u_long enabled = 1;
    return ::ioctlsocket(socket, FIONBIO, &enabled) == 0;
#else
    int enabled = 1;
    return ::ioctl(socket, FIONBIO, &enabled) == 0;
#endif
}

#ifdef _WIN32
bool CreateReadinessPair(net_socket* read_socket, net_socket* signal_socket) {
    *read_socket = kInvalidSocket;
    *signal_socket = kInvalidSocket;

    net_socket reader = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (!IsValidSocket(reader)) {
        return false;
    }

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = 0;
    if (::bind(reader, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) < 0) {
        CloseSocket(reader);
        return false;
    }

    socklen_t address_len = sizeof(address);
    if (::getsockname(reader, reinterpret_cast<sockaddr*>(&address), &address_len) < 0) {
        CloseSocket(reader);
        return false;
    }

    net_socket signaler = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (!IsValidSocket(signaler) ||
        ::connect(signaler, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) < 0 ||
        !SetSocketNonBlocking(reader) || !SetSocketNonBlocking(signaler)) {
        CloseSocket(signaler);
        CloseSocket(reader);
        return false;
    }

    *read_socket = reader;
    *signal_socket = signaler;
    return true;
}
#endif

Direct::Routes direct_routes;
std::atomic<u64> received_probes{}, received_checks{}, received_signaling{}, send_errors{};
std::atomic<u64> activation_in{}, offer_in{}, activation_sent{}, offer_sent{};
std::atomic<u64> activation_errors{}, offer_errors{}, queue_drops{}, unverified_v6{};

// Only the fixed control / handshake headers on the signaling vport.
// Count activation and offer separately, as in the aggregate reports.
void TraceSignal(const u8* bytes, size_t size, Trace::Action action, bool six, int error = 0) {
    if (size < 6 || std::memcmp(bytes, "SHAD", 4) != 0)
        return;
    static constexpr const char* controls[] = {
        nullptr, "activation", "activation ack", "close", "established"};
    static constexpr const char* handshakes[] = {
        nullptr, "offer", "accept", "check", "check ack", "connect back"};
    const auto kind = bytes[5];
    const bool control = size == 0x32 && bytes[4] == 0x10;
    const bool handshake = size == 0x3e && bytes[4] == 0x07;
    if (!kind || !(control ? kind < std::size(controls) : handshake && kind < std::size(handshakes)))
        return;
    if (kind == 1) {
        switch (action) {
        case Trace::Action::Sent: ++(control ? activation_sent : offer_sent); break;
        case Trace::Action::Received: ++(control ? activation_in : offer_in); break;
        case Trace::Action::Failed: ++(control ? activation_errors : offer_errors); break;
        default: break;
        }
    }
    Trace::Packet(control ? controls[kind] : handshakes[kind], action, six, error);
}

class P2PTransport {
public:
    static P2PTransport& Instance() {
        static P2PTransport transport;
        return transport;
    }

    ~P2PTransport() {
        Stop();
    }

    bool Start() {
#if !defined(__linux__) && !defined(_WIN32)
        LOG_ERROR(Lib_Net, "P2P transport is currently supported on Linux and Windows");
        return false;
#else
        std::lock_guard lock(start_mutex);
        if (running.load(std::memory_order_acquire)) {
            return true;
        }

        host_socket = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (!IsValidSocket(host_socket)) {
            LOG_ERROR(Lib_Net, "P2P transport socket() failed error={}", LastSocketError());
            return false;
        }

        int one = 1;
        (void)::setsockopt(host_socket, SOL_SOCKET, SO_REUSEADDR,
                           reinterpret_cast<const char*>(&one), sizeof(one));
        if (!SetSocketNonBlocking(host_socket)) {
            LOG_ERROR(Lib_Net, "P2P transport failed to make socket nonblocking error={}",
                      LastSocketError());
            CloseSocket(host_socket);
            return false;
        }

        u16 requested_port = 0;
        if (const char* env = std::getenv("SHADPS4_P2P_PORT"); env != nullptr && *env != '\0') {
            char* end = nullptr;
            const long parsed = std::strtol(env, &end, 10);
            if (end == env || *end != '\0' || parsed < 1 || parsed > 65535) {
                LOG_ERROR(Lib_Net, "Invalid SHADPS4_P2P_PORT='{}'", env);
                CloseSocket(host_socket);
                return false;
            }
            requested_port = static_cast<u16>(parsed);
        }

        sockaddr_in bind_addr{};
        bind_addr.sin_family = AF_INET;
        // SHADPS4_P2P_LOCAL=1 (tests on one PC): this PC only, so Windows Firewall has nothing to ask.
        const char* local_only = std::getenv("SHADPS4_P2P_LOCAL");
        loopback_only = local_only != nullptr && *local_only == '1';
        bind_addr.sin_addr.s_addr = htonl(loopback_only ? INADDR_LOOPBACK : INADDR_ANY);
        bind_addr.sin_port = htons(requested_port);

        if (::bind(host_socket, reinterpret_cast<sockaddr*>(&bind_addr), sizeof(bind_addr)) < 0) {
            LOG_ERROR(Lib_Net, "P2P transport bind(port={}) failed error={}", requested_port,
                      LastSocketError());
            CloseSocket(host_socket);
            return false;
        }

        sockaddr_in actual{};
        socklen_t actual_len = sizeof(actual);
        if (::getsockname(host_socket, reinterpret_cast<sockaddr*>(&actual), &actual_len) < 0) {
            LOG_ERROR(Lib_Net, "P2P transport getsockname() failed error={}", LastSocketError());
            CloseSocket(host_socket);
            return false;
        }

        physical_port = ntohs(actual.sin_port);
        running.store(true, std::memory_order_release);
        receive_thread = std::thread(&P2PTransport::ReceiveMain, this);

        LOG_INFO(Lib_Net,
                 "P2P transport ready: UDP physical_port={} (set SHADPS4_P2P_PORT to pin it)",
                 physical_port);
        return true;
#endif
    }

    void Stop() {
#if defined(__linux__) || defined(_WIN32)
        std::lock_guard lock(start_mutex);
        if (!running.exchange(false, std::memory_order_acq_rel)) {
            return;
        }

        if (receive_thread.joinable()) {
            receive_thread.join();
        }

        auto v6 = socket6.exchange(kInvalidSocket);
        CloseSocket(v6);
        direct_handler.store(nullptr);
        CloseSocket(host_socket);
        physical_port = 0;
#endif
    }

    bool StartDirect(Direct::Handler handler, bool ipv6) {
        std::lock_guard lock(start_mutex);
        if (!running.load() || loopback_only)
            return false;
        direct_handler.store(handler);
        if (!ipv6 || IsValidSocket(socket6.load()))
            return ipv6;
        auto sock = ::socket(AF_INET6, SOCK_DGRAM, IPPROTO_UDP);
        if (!IsValidSocket(sock))
            return false;
        const int one = 1;
        sockaddr_in6 local{};
        local.sin6_family = AF_INET6;
        local.sin6_port = htons(physical_port);
        if (::setsockopt(sock, IPPROTO_IPV6, IPV6_V6ONLY,
                         reinterpret_cast<const char*>(&one), sizeof(one)) ||
            !SetSocketNonBlocking(sock) ||
            ::bind(sock, reinterpret_cast<sockaddr*>(&local), sizeof(local))) {
            CloseSocket(sock);
            return false;
        }
        socket6.store(sock);
        return true;
    }

    int SendDatagram(Direct::Endpoint target, const u8* data, size_t size,
                     Receive::Family* stats = nullptr) {
        const auto* bytes = reinterpret_cast<const char*>(data);
        const int len = static_cast<int>(size);
        int sent;
        if (target.IsV6()) {
            sockaddr_in6 to{};
            to.sin6_family = AF_INET6;
            to.sin6_port = target.port;
            std::memcpy(&to.sin6_addr, target.v6.data(), target.v6.size());
            sent = static_cast<int>(::sendto(socket6.load(), bytes, len, 0,
                                        reinterpret_cast<const sockaddr*>(&to), sizeof(to)));
        } else {
            sockaddr_in to{};
            to.sin_family = AF_INET;
            to.sin_addr.s_addr = target.ip;
            to.sin_port = target.port;
            sent = static_cast<int>(::sendto(host_socket, bytes, len, 0,
                                        reinterpret_cast<const sockaddr*>(&to), sizeof(to)));
        }
        const int error = sent == len ? 0 : sent < 0 ? LastSocketError() : -1;
        if (sent != len)
            ++send_errors;
        if (stats) {
            if (sent != len)
                stats->RecordError(error);
            else
                stats->datagrams.fetch_add(1, std::memory_order_relaxed);
            const char* label = stats == &Receive::direct_sends.probes ? "probe" :
                                stats == &Receive::direct_sends.challenges ? "challenge" : "reply";
            Trace::Packet(label, sent == len ? Trace::Action::Sent : Trace::Action::Failed,
                          target.IsV6(), error);
        }
        return sent;
    }

    bool IsReady() const {
        return running.load(std::memory_order_acquire);
    }

#ifdef BBVR_LOCAL_RELAY_TEST
    UdpRelay::LoopbackRoutes test_routes;

    bool SendRelayPacket(u16 port, UdpRelay::Bytes wire) {
        return SendDatagram({htonl(INADDR_LOOPBACK), htons(port)}, wire.data(), wire.size()) ==
               static_cast<int>(wire.size());
    }
#endif

    u16 PhysicalPort() const {
        return physical_port;
    }

    bool RegisterSocket(P2PSocket* socket, u16 requested_vport_nbo, u16* actual_vport_nbo) {
        if (socket == nullptr || actual_vport_nbo == nullptr) {
            return false;
        }

        std::lock_guard lock(registry_mutex);
        u16 vport = requested_vport_nbo;

        // vport 0 acts as an ephemeral request in this PoC.
        if (vport == 0) {
            for (u32 attempt = 0; attempt < 35000; ++attempt) {
                if (next_ephemeral_vport >= 65535) {
                    next_ephemeral_vport = 30000;
                }
                const u16 candidate_host = next_ephemeral_vport++;
                const u16 candidate_nbo = htons(candidate_host);
                if (candidate_nbo == kSignalingVPortNbo || candidate_nbo == kSideVPortNbo ||
                    candidate_nbo == kDoubleVPortNbo || game_sockets.contains(candidate_nbo)) {
                    continue;
                }
                vport = candidate_nbo;
                break;
            }
        }

        if (vport == 0 || vport == kSignalingVPortNbo || vport == kSideVPortNbo || vport == kDoubleVPortNbo ||
            game_sockets.contains(vport)) {
            return false;
        }

        game_sockets.emplace(vport, socket);
        *actual_vport_nbo = vport;
        return true;
    }

    void UnregisterSocket(P2PSocket* socket, u16 vport_nbo) {
        std::lock_guard lock(registry_mutex);
        const auto it = game_sockets.find(vport_nbo);
        if (it != game_sockets.end() && it->second == socket) {
            game_sockets.erase(it);
        }
    }

    int SendFrame(u16 source_vport_nbo, u16 dest_vport_nbo, const void* data, u32 len,
                  u32 dest_addr_nbo, u16 dest_port_nbo, bool* skip_duplicate = nullptr) {
#if !defined(__linux__) && !defined(_WIN32)
        return -1;
#else
        if (!Start() || !IsValidSocket(host_socket) || (data == nullptr && len != 0) ||
            len > kMaxP2PPayload || dest_addr_nbo == 0 || dest_port_nbo == 0) {
            return -1;
        }

        std::vector<u8> framed(kVPortHeaderSize + len);
        std::memcpy(framed.data(), &source_vport_nbo, sizeof(source_vport_nbo));
        std::memcpy(framed.data() + sizeof(source_vport_nbo), &dest_vport_nbo,
                    sizeof(dest_vport_nbo));
        if (len != 0) {
            std::memcpy(framed.data() + kVPortHeaderSize, data, len);
        }

        if (NetTestLose()) {
            return static_cast<int>(len); // (tests: lost on the way)
        }
#ifdef BBVR_LOCAL_RELAY_TEST
        if (loopback_only && dest_addr_nbo == htonl(INADDR_LOOPBACK)) {
            const auto result = test_routes.Send(ntohs(dest_port_nbo), framed,
                [this](u16 port, UdpRelay::Bytes wire) { return SendRelayPacket(port, wire); });
            if (result != UdpRelay::LoopbackRoutes::Result::Direct) {
                return result == UdpRelay::LoopbackRoutes::Result::Consumed ? static_cast<int>(len) : -1;
            }
        }
#endif
#ifdef BBVR_UDP_RELAY
        const auto via = UdpRelay::game_routes.Send({dest_addr_nbo, dest_port_nbo}, framed,
            [this](Direct::Endpoint server, UdpRelay::Bytes wire) {
                return SendDatagram(server, wire.data(), wire.size()) == static_cast<int>(wire.size());
            });
        if (via != UdpRelay::GameRoutes::Result::Direct) {
            if (via != UdpRelay::GameRoutes::Result::Sent)
                return -1;
            if (skip_duplicate && !UdpRelay::Client::FitsTwoCopies(framed.size()))
                *skip_duplicate = true;
            return static_cast<int>(len);
        }
#endif
        const auto target = direct_routes.Translate({dest_addr_nbo, dest_port_nbo}, false);
        // Hold off the native activation until the IPv6 check succeeds.
        // Signaling owns the retry timer and the original deadline.
        if (Direct::Virtual(target.ip) && direct_handler.load()) {
            if (dest_vport_nbo == kSignalingVPortNbo)
                TraceSignal(framed.data() + kVPortHeaderSize, len, Trace::Action::Deferred, true);
            return static_cast<int>(len);
        }
        if (NetTestDirectCut()) {
            return static_cast<int>(len); // (tests: the direct path is blocked)
        }
        const int rc = SendDatagram(target, framed.data(), framed.size());
        const int error = rc < 0 ? LastSocketError() : 0;
        if (dest_vport_nbo == kSignalingVPortNbo) {
            const bool ok = rc == static_cast<int>(framed.size());
            TraceSignal(framed.data() + kVPortHeaderSize, len,
                        ok ? Trace::Action::Sent : Trace::Action::Failed, target.IsV6(), error);
        }
        if (rc > 0) {
            PacketLogDatagram("OUT", dest_addr_nbo, dest_port_nbo, framed.data(), static_cast<size_t>(rc));
        }
        if (rc < 0) {
            LOG_DEBUG(Lib_Net, "P2P sendto failed error={} dst={:#x}:{}", error,
                      dest_addr_nbo, ntohs(dest_port_nbo));
            return -1;
        }
        if (static_cast<size_t>(rc) != framed.size()) {
            LOG_WARNING(Lib_Net, "P2P short UDP send: {} of {} bytes", rc, framed.size());
            return -1;
        }
        return static_cast<int>(len);
#endif
    }

    // (BB-VR co-op) A game frame: as it is, or to a peer that runs this build twice in an envelope
    // (kDoubleVPortNbo) when doubling is on.
    int SendGameFrame(u16 source_vport_nbo, u16 dest_vport_nbo, const void* data, u32 len, u32 dest_addr_nbo,
                      u16 dest_port_nbo) {
        static const bool doubling = [] {
            // (On by default. Measured 2026-12-09 at 25% loss: without it the summon failed in 2 of
            // 3 sessions, with it it completed, for some 3 KB/s more. VR_COOP_NET_DOUBLE=0: off.)
            const char* v = std::getenv("VR_COOP_NET_DOUBLE");
            return v == nullptr || v[0] != '0';
        }();
        bool ours = false;
        if (doubling && len + kDoubleHeaderSize <= kMaxP2PPayload) {
            std::lock_guard lock(side_mutex);
            const s64 now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                std::chrono::steady_clock::now().time_since_epoch()).count();
            for (const auto& peer : side_peers) {
                // (Only while he keeps proving he takes doubled frames: a hello on 0xBB58 within 5 s.)
                ours = ours || (peer.addr == dest_addr_nbo && peer.port == dest_port_nbo &&
                                peer.ours_ns != 0 && now - peer.ours_ns < 5'000'000'000);
            }
        }
        if (!ours) {
            return SendFrame(source_vport_nbo, dest_vport_nbo, data, len, dest_addr_nbo, dest_port_nbo);
        }
        std::vector<u8> wrapped(kDoubleHeaderSize + len);
        const u16 id = double_id.fetch_add(1, std::memory_order_relaxed);
        std::memcpy(wrapped.data(), &id, 2);
        std::memcpy(wrapped.data() + 2, &source_vport_nbo, 2);
        std::memcpy(wrapped.data() + 4, &dest_vport_nbo, 2);
        if (len != 0) {
            std::memcpy(wrapped.data() + kDoubleHeaderSize, data, len);
        }
        // Keep normal duplicates and the second try after a local error.
        // A second oversized relay copy would exhaust the sender's burst.
        bool skip_duplicate = false;
        const int a = SendFrame(kDoubleVPortNbo, kDoubleVPortNbo, wrapped.data(), static_cast<u32>(wrapped.size()),
                                dest_addr_nbo, dest_port_nbo, &skip_duplicate);
        if (skip_duplicate)
            return static_cast<int>(len);
        const int b = SendFrame(kDoubleVPortNbo, kDoubleVPortNbo, wrapped.data(), static_cast<u32>(wrapped.size()),
                                dest_addr_nbo, dest_port_nbo);
        if (double_sent.fetch_add(1, std::memory_order_relaxed) == 0) {
            LOG_INFO(Core, "VR coop NET: the game's own frames to a player on this build now go twice");
        }
        return a < 0 && b < 0 ? -1 : static_cast<int>(len);
    }

    // (BB-VR co-op) An address the game itself just sent a game frame to: a peer of the session.
    void NoteGamePeer(u32 addr_nbo, u16 port_nbo) {
        const s64 now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                            std::chrono::steady_clock::now().time_since_epoch())
                            .count();
        std::lock_guard lock(side_mutex);
        for (auto& peer : side_peers) {
            if (peer.addr == addr_nbo && peer.port == port_nbo) {
                if (now - peer.seen_ns > kSidePeerNs) {
                    peer = {addr_nbo, port_nbo, now, now};
                }
                peer.seen_ns = now;
                return;
            }
        }
        std::erase_if(side_peers, [now](const SidePeer& p) { return now - p.seen_ns > kSidePeerNs; });
        if (side_peers.size() < 8) {
            side_peers.push_back({addr_nbo, port_nbo, now, now});
        }
    }

    // The side frame to every peer the game sent to within kSidePeerNs. Returns how many.
    int SendSide(const void* data, u32 len) {
        const s64 now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                            std::chrono::steady_clock::now().time_since_epoch())
                            .count();
        std::array<SidePeer, 8> to{};
        size_t count = 0;
        {
            std::lock_guard lock(side_mutex);
            std::erase_if(side_peers,
                          [now](const SidePeer& p) { return now - p.seen_ns > kSidePeerNs; });
            for (const auto& peer : side_peers) {
                to[count++] = peer;
            }
        }
        int sent = 0;
        for (size_t i = 0; i < count; ++i) {
            sent += SendFrame(kSideVPortNbo, kSideVPortNbo, data, len, to[i].addr, to[i].port) >= 0;
        }
        // "I take doubled frames": an empty frame on their port, once a second (a review,
        // 2026-12-09: a side frame alone does not prove it; an older build of this branch sends
        // those and would have lost every doubled frame).
        if (now - double_hello_ns.load(std::memory_order_relaxed) > 1'000'000'000) {
            double_hello_ns.store(now, std::memory_order_relaxed);
            for (size_t i = 0; i < count; ++i) {
                SendFrame(kDoubleVPortNbo, kDoubleVPortNbo, nullptr, 0, to[i].addr, to[i].port);
            }
        }
        return sent;
    }

    // Is this address one the game is sending to (a side frame from anyone else is dropped)?
    s64 SidePeerSince(u32 addr_nbo, u16 port_nbo) {
        const s64 now = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        std::lock_guard lock(side_mutex);
        for (const auto& peer : side_peers) {
            if (peer.addr == addr_nbo && peer.port == port_nbo && now - peer.seen_ns <= kSidePeerNs) {
                return peer.first_ns;
            }
        }
        return 0;
    }

    int ListSidePeers(P2PSidePeerInfo* out, int max) {
        const s64 now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                            std::chrono::steady_clock::now().time_since_epoch())
                            .count();
        std::lock_guard lock(side_mutex);
        int n = 0;
        for (const auto& peer : side_peers) {
            if (n < max && now - peer.seen_ns <= kSidePeerNs) {
                out[n++] = {peer.addr, peer.port, peer.first_ns};
            }
        }
        return n;
    }

    void SetSideHandler(P2PSideHandler handler) {
        side_handler.store(handler, std::memory_order_release);
    }

    void SetStunHandler(P2PStunHandler handler) {
        stun_handler.store(handler, std::memory_order_release);
    }

    int SendRaw(const void* data, u32 len, u32 dest_addr_nbo, u16 dest_port_nbo) {
        const auto* bytes = static_cast<const u8*>(data);
        auto* stats = Receive::direct_sends.Classify(bytes, len);
        if (!Start() || !IsValidSocket(host_socket) || data == nullptr || len == 0) {
            if (stats)
                stats->RecordError(-2);
            return -1;
        }
        // (tests: the direct path is blocked. STUN still answers.)
        if (NetTestDirectCut() && dest_port_nbo != htons(3478) && dest_port_nbo != htons(19302)) {
            return static_cast<int>(len);
        }
        const int sent = SendDatagram({dest_addr_nbo, dest_port_nbo}, bytes, len, stats);
        if (sent > 0) {
            PacketLogDatagram("OUT", dest_addr_nbo, dest_port_nbo, static_cast<const u8*>(data),
                              static_cast<size_t>(sent));
        }
        return sent;
    }

    bool LoopbackOnly() const {
        return loopback_only;
    }

    int SendInternal(const void* data, u32 len, u32 dest_addr_nbo, u16 dest_port_nbo) {
        return SendFrame(kSignalingVPortNbo, kSignalingVPortNbo, data, len, dest_addr_nbo,
                         dest_port_nbo);
    }

    int ReceiveInternal(InternalChannel channel, void* buf, u32 len, u32* from_addr,
                        u16* from_port) {
        std::lock_guard lock(internal_mutex);
        auto& queue = QueueFor(channel);
        if (queue.empty()) {
            return -1;
        }

        QueuedPacket packet = std::move(queue.front());
        internal_budgets[static_cast<size_t>(channel)].bytes -= packet.payload.size();
        queue.pop_front();

        const u32 copy_len = static_cast<u32>(std::min<size_t>(len, packet.payload.size()));
        if (copy_len != 0 && buf != nullptr) {
            std::memcpy(buf, packet.payload.data(), copy_len);
        }
        if (from_addr != nullptr) {
            *from_addr = packet.source_addr;
        }
        if (from_port != nullptr) {
            *from_port = packet.source_port;
        }
        return static_cast<int>(copy_len);
    }

private:
    P2PTransport() = default;

    std::deque<QueuedPacket>& QueueFor(InternalChannel channel) {
        switch (channel) {
        case InternalChannel::Signaling:
            return signaling_queue;
        case InternalChannel::Control:
            return control_queue;
        case InternalChannel::Matching2:
            return matching2_queue;
        }
        return signaling_queue;
    }

    static InternalChannel ClassifyInternal(const u8* payload, size_t size) {
        if (size >= 5 && std::memcmp(payload, "SHAD", 4) == 0) {
            if (payload[4] == 0x21) {
                return InternalChannel::Matching2;
            }
            if (payload[4] == 0x10) {
                return InternalChannel::Control;
            }
        }
        // STUN echo (6 bytes) and generic signaling 0x05/0x06/0x07 land here.
        return InternalChannel::Signaling;
    }

    void PushInternal(InternalChannel channel, u32 from_addr, u16 from_port, const u8* payload,
                      size_t size) {
        std::lock_guard lock(internal_mutex);
        auto& queue = QueueFor(channel);
        auto& budget = internal_budgets[static_cast<size_t>(channel)];
        if (budget.CanQueue(queue.size(), size)) {
            queue.push_back({from_addr, from_port, {payload, payload + size}});
            budget.bytes += size;
        } else {
            ++queue_drops;
            Trace::Note("signaling queue full");
        }
    }

    void ReceiveMain() {
#if defined(__linux__) || defined(_WIN32)
        std::vector<u8> buffer(65536);
        bool prefer_v6 = false;
        auto& stats = Receive::socket_stats;
        auto last_poll = std::chrono::steady_clock::now();
        while (running.load(std::memory_order_acquire)) {
            const auto poll = std::chrono::steady_clock::now();
            stats.Gap(std::chrono::duration_cast<std::chrono::milliseconds>(poll - last_poll).count());
            last_poll = poll;
#if defined(BBVR_LOCAL_RELAY_TEST) || defined(BBVR_UDP_RELAY)
            bool relayed_frame = false;
#else
            constexpr bool relayed_frame = false;
#endif
#ifdef BBVR_UDP_RELAY
            auto& fallback = UdpRelay::game_routes;
            const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                poll.time_since_epoch()).count();
            const auto emit = [&](Direct::Endpoint to, UdpRelay::Bytes wire) {
                const bool direct = to != fallback.Server();
                if (direct)
                    to = direct_routes.Translate(to, false);
                if (!Direct::Virtual(to.ip) && !(direct && NetTestDirectCut()))
                    SendDatagram(to, wire.data(), wire.size());
            };
            if (fallback.Due(now_ms))
                fallback.Poll(now_ms, UdpRelay::WallSeconds(), emit);
#endif
#ifdef BBVR_LOCAL_RELAY_TEST
            auto relay_send = [this](u16 port, UdpRelay::Bytes wire) { SendRelayPacket(port, wire); };
            if (loopback_only) {
                test_routes.Poll(std::chrono::duration_cast<std::chrono::milliseconds>(
                                     poll.time_since_epoch()).count(), relay_send);
            }
#endif
            const auto v6 = socket6.load();
            const bool dual = IsValidSocket(v6);
            // Both sockets are nonblocking. Drain fairly and sleep only if
            // neither has data, retaining the original IPv4-only fast path.
            sockaddr_storage address{};
            auto receive = [&](bool ipv6) {
                const auto socket = ipv6 ? v6 : host_socket;
                socklen_t len = sizeof(address);
                return ::recvfrom(socket, reinterpret_cast<char*>(buffer.data()),
                                  static_cast<int>(buffer.size()), 0,
                                  reinterpret_cast<sockaddr*>(&address), &len);
            };
            bool six = dual && prefer_v6;
            auto rc = stats.Poll(dual, six, receive, LastSocketError, IsRetryableSocketError,
                                 [](bool ipv6, int code) {
                Trace::Packet("first receive error", Trace::Action::Failed, ipv6, code);
                LOG_WARNING(Lib_Net, "P2P IPv{} recvfrom failed error={}", ipv6 ? 6 : 4, code);
            });
            if (rc < 0) {
                WaitForDatagram(host_socket, v6);
                continue;
            }
            prefer_v6 = !six;
            Direct::Endpoint source;
            if (six) {
                const auto& in = reinterpret_cast<const sockaddr_in6&>(address);
                source.port = in.sin6_port;
                std::memcpy(source.v6.data(), &in.sin6_addr, source.v6.size());
            } else {
                const auto& in = reinterpret_cast<const sockaddr_in&>(address);
                source = {in.sin_addr.s_addr, in.sin_port};
                if (!source.ip) {
                    ++stats.malformed;
                    continue;
                }
#ifdef BBVR_UDP_RELAY
                if (fallback.Enabled() && source == fallback.Server()) {
                    size_t decoded = 0;
                    fallback.Receive(source, {buffer.data(), static_cast<size_t>(rc)}, emit,
                        [&](Direct::Endpoint peer, UdpRelay::Bytes frame) {
                            source = peer;
                            decoded = frame.size();
                            std::memcpy(buffer.data(), frame.data(), decoded);
                        });
                    if (!decoded)
                        continue;
                    relayed_frame = true;
                    rc = static_cast<decltype(rc)>(decoded);
                }
#endif
#ifdef BBVR_LOCAL_RELAY_TEST
                // Decode before logging or classifying. An invalid relay frame
                // must never be interpreted as a direct packet from the server.
                if (!relayed_frame && loopback_only && source.ip == htonl(INADDR_LOOPBACK)) {
                    size_t decoded = 0;
                    if (test_routes.Receive(ntohs(source.port),
                            {buffer.data(), static_cast<size_t>(rc)}, relay_send,
                            [&](u16 peer, UdpRelay::Bytes frame) {
                                source.port = htons(peer);
                                decoded = frame.size();
                                std::memcpy(buffer.data(), frame.data(), decoded);
                            })) {
                        if (!decoded)
                            continue;
                        relayed_frame = true;
                        rc = static_cast<decltype(rc)>(decoded);
                    }
                }
#endif
                if (rc > 0)
                    PacketLogDatagram("IN ", source.ip, source.port, buffer.data(), rc);
            }
            // Direct checks are STUN-shaped and never enter a game queue.
            // Only virtual-port traffic is relayed. Its payload can resemble
            // a direct probe but must never change the direct route.
            if (!relayed_frame && rc >= 20 && (buffer[0] & 0xC0) == 0 &&
                buffer[4] == 0x21 && buffer[5] == 0x12 &&
                buffer[6] == 0xA4 && buffer[7] == 0x42 &&
                static_cast<size_t>((buffer[2] << 8) | buffer[3]) + 20 == static_cast<size_t>(rc)) {
#ifdef BBVR_UDP_RELAY
                if (rc == 60 && buffer[20] == 0xc0 && buffer[21] == 0xbd && fallback.Enabled()) {
                    fallback.OnCheck(direct_routes.Translate(source, true),
                                     {buffer.data(), static_cast<size_t>(rc)}, now_ms, emit);
                    continue;
                }
#endif
                if (rc == 44 && buffer[20] == 0xc0 && buffer[21] == 0xbc) {
                    ++received_checks;
                    Trace::Packet(buffer[24] ? "reply" : "challenge", Trace::Action::Received, six);
                    if (auto handler = direct_handler.load())
                        handler(source, buffer.data(), rc);
                } else if (!six) {
                    if (rc == 32 && buffer[20] == 0xc0 && buffer[21] == 0xbb) {
                        ++received_probes;
                        Trace::Packet("probe", Trace::Action::Received, false);
                    }
                    if (auto handler = stun_handler.load())
                        handler(source.ip, source.port, buffer.data(), rc);
                }
                continue;
            }

            if (Direct::Virtual(source.ip) && direct_handler.load()) {
                ++stats.malformed;
                continue;
            }
            const auto logical = relayed_frame ? source : direct_routes.Translate(source, true);
            if (logical.IsV6()) {
                ++unverified_v6;
                Trace::Note("IPv6 route unverified");
                continue; // Never expose unconfirmed IPv6 sources to the game.
            }
            sockaddr_in from{};
            from.sin_addr.s_addr = logical.ip;
            from.sin_port = logical.port;
            if (rc < static_cast<decltype(rc)>(kVPortHeaderSize)) {
                ++stats.malformed;
                LOG_DEBUG(Lib_Net, "P2P dropping too-short UDP frame size={}", rc);
                continue;
            }

            u16 source_vport_nbo = 0;
            u16 dest_vport_nbo = 0;
            std::memcpy(&source_vport_nbo, buffer.data(), sizeof(source_vport_nbo));
            std::memcpy(&dest_vport_nbo, buffer.data() + sizeof(source_vport_nbo),
                        sizeof(dest_vport_nbo));

            const u8* payload = buffer.data() + kVPortHeaderSize;
            const size_t payload_size = static_cast<size_t>(rc) - kVPortHeaderSize;

            if (dest_vport_nbo == kSignalingVPortNbo) {
                ++received_signaling;
                TraceSignal(payload, payload_size, Trace::Action::Received, six);
                PushInternal(ClassifyInternal(payload, payload_size), from.sin_addr.s_addr,
                             from.sin_port, payload, payload_size);
                continue;
            }

            if (dest_vport_nbo == kSideVPortNbo) {
                if (const auto handler = side_handler.load(std::memory_order_acquire);
                    handler != nullptr) {
                    if (const s64 since = SidePeerSince(from.sin_addr.s_addr, from.sin_port)) {
                        handler(from.sin_addr.s_addr, from.sin_port, since, payload, payload_size);
                    }
                }
                continue;
            }

            const u8* game_payload = payload;
            size_t game_size = payload_size;
            if (dest_vport_nbo == kDoubleVPortNbo) {
                // A hello (nothing in it): he takes doubled frames.
                if (payload_size < kDoubleHeaderSize) {
                    MarkOurs(from.sin_addr.s_addr, from.sin_port);
                    continue;
                }
                // A doubled game frame: once only, then on to its socket as the game sent it. (From
                // anyone, as a plain game frame is: the peer list forgets a player this game has
                // not sent to for 3 s, a load, and must not lose his frames then.)
                u16 id = 0;
                std::memcpy(&id, payload, 2);
                if (!TakeDoubleId(from.sin_addr.s_addr, from.sin_port, id)) {
                    continue; // its second copy
                }
                std::memcpy(&source_vport_nbo, payload + 2, 2);
                std::memcpy(&dest_vport_nbo, payload + 4, 2);
                game_payload = payload + kDoubleHeaderSize;
                game_size = payload_size - kDoubleHeaderSize;
                if (dest_vport_nbo == kSignalingVPortNbo || dest_vport_nbo == kSideVPortNbo ||
                    dest_vport_nbo == kDoubleVPortNbo) {
                    ++stats.malformed;
                    continue; // (only ever a game socket's)
                }
            }

            std::lock_guard lock(registry_mutex);
            const auto it = game_sockets.find(dest_vport_nbo);
            if (it == game_sockets.end() || it->second == nullptr) {
                ++stats.unbound;
                LOG_TRACE(Lib_Net, "P2P RX no socket for dst_vport={}", ntohs(dest_vport_nbo));
                continue;
            }

            it->second->EnqueuePacket(from.sin_addr.s_addr, from.sin_port, source_vport_nbo,
                                      game_payload, game_size);
        }
#endif
    }

    mutable std::mutex start_mutex;
    std::atomic<bool> running{false};
    std::thread receive_thread;

    net_socket host_socket{kInvalidSocket};
    std::atomic<net_socket> socket6{kInvalidSocket};
    std::atomic<Direct::Handler> direct_handler{};
    u16 physical_port{0};
    bool loopback_only{false};
    std::atomic<P2PStunHandler> stun_handler{nullptr};

    std::mutex registry_mutex;
    std::unordered_map<u16, P2PSocket*> game_sockets;
    u16 next_ephemeral_vport{30000};

    struct SidePeer {
        u32 addr{};
        u16 port{};
        s64 seen_ns{};
        s64 first_ns{};
        s64 ours_ns{0}; // his last hello on the doubled frames' port (0: never)
    };
    // The doubled frames last taken, from anyone (a ring; the receive thread only).
    struct TakenId {
        u32 addr{};
        u16 port{};
        u16 id{};
    };
    std::array<TakenId, 256> double_taken{};
    u32 double_taken_n{0};
    std::atomic<s64> double_hello_ns{0};
    std::atomic<u16> double_id{1};
    std::atomic<u32> double_sent{0};

    void MarkOurs(u32 addr_nbo, u16 port_nbo) {
        const s64 now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                            std::chrono::steady_clock::now().time_since_epoch()).count();
        std::lock_guard lock(side_mutex);
        for (auto& peer : side_peers) {
            if (peer.addr == addr_nbo && peer.port == port_nbo) {
                peer.ours_ns = now;
            }
        }
    }

    // True the first time `id` comes from that address (of the last 256 taken from anyone).
    bool TakeDoubleId(u32 addr_nbo, u16 port_nbo, u16 id) {
        const u32 have = std::min<u32>(double_taken_n, static_cast<u32>(double_taken.size()));
        for (u32 i = 0; i < have; ++i) {
            const TakenId& t = double_taken[i];
            if (t.id == id && t.addr == addr_nbo && t.port == port_nbo) {
                return false;
            }
        }
        double_taken[double_taken_n++ % double_taken.size()] = {addr_nbo, port_nbo, id};
        return true;
    }
    std::mutex side_mutex;
    std::vector<SidePeer> side_peers;
    std::atomic<P2PSideHandler> side_handler{nullptr};

    std::mutex internal_mutex;
    std::array<P2PReceiveBudget, 3> internal_budgets{};
    std::deque<QueuedPacket> signaling_queue;
    std::deque<QueuedPacket> control_queue;
    std::deque<QueuedPacket> matching2_queue;
};

int ReadIntegerOption(const void* optval, u32 optlen, int* out) {
    if (optval == nullptr || out == nullptr) {
        return FailWith(ORBIS_NET_EFAULT);
    }
    if (optlen < sizeof(int)) {
        return FailWith(ORBIS_NET_EINVAL);
    }
    std::memcpy(out, optval, sizeof(int));
    return 0;
}

int WriteIntegerOption(void* optval, u32* optlen, int value) {
    if (optval == nullptr || optlen == nullptr) {
        return FailWith(ORBIS_NET_EFAULT);
    }
    if (*optlen < sizeof(int)) {
        return FailWith(ORBIS_NET_EINVAL);
    }
    std::memcpy(optval, &value, sizeof(int));
    *optlen = sizeof(int);
    return 0;
}

} // namespace

P2PSocket::P2PSocket(int domain, int type, int protocol) : Socket(domain, type, protocol) {
#ifdef _WIN32
    if (!CreateReadinessPair(&readiness_fd, &readiness_signal_fd)) {
        LOG_ERROR(Lib_Net, "P2P readiness socket pair failed error={}", LastSocketError());
        valid = false;
    }
#elif defined(__linux__)
    readiness_fd = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (readiness_fd < 0) {
        LOG_ERROR(Lib_Net, "P2P eventfd() failed errno={}", errno);
        valid = false;
    }
#endif
}

P2PSocket::~P2PSocket() {
    Close();
}

int P2PSocket::Close() {
    std::lock_guard lock(m_mutex);
    if (!valid) {
        return 0;
    }

    if (bound) {
        P2PTransport::Instance().UnregisterSocket(this, local_addr.sin_vport);
        bound = false;
    }

    {
        std::lock_guard receive_lock(receive_mutex);
        valid = false;
    }
    connected = false;
    receive_cv.notify_all();

#ifdef _WIN32
    CloseSocket(readiness_signal_fd);
    CloseSocket(readiness_fd);
#elif defined(__linux__)
    if (readiness_fd >= 0) {
        ::close(readiness_fd);
        readiness_fd = -1;
    }
#endif
    return 0;
}

int P2PSocket::SetSocketOptions(int level, int optname, const void* optval, u32 optlen) {
    if (level != ORBIS_NET_SOL_SOCKET) {
        LOG_WARNING(Lib_Net, "P2P setsockopt ignoring non-SOL_SOCKET level={} opt={}", level,
                    optname);
        return 0;
    }

    int value = 0;
    switch (optname) {
    case ORBIS_NET_SO_RCVBUF: {
        if (ReadIntegerOption(optval, optlen, &value) < 0) {
            return -1;
        }
        if (value <= 0) {
            return FailWith(ORBIS_NET_EINVAL);
        }
        std::lock_guard lock(receive_mutex);
        receive_budget.limit = std::min<size_t>(value, P2PReceiveBudget::MaxBytes);
        return 0;
    }
    case ORBIS_NET_SO_NBIO:
    case ORBIS_NET_SO_USECRYPTO:
    case ORBIS_NET_SO_USESIGNATURE:
    case ORBIS_NET_SO_REUSEADDR:
    case ORBIS_NET_SO_REUSEPORT:
    case ORBIS_NET_SO_KEEPALIVE:
    case ORBIS_NET_SO_BROADCAST:
    case ORBIS_NET_SO_ONESBCAST:
    case ORBIS_NET_SO_SNDBUF:
    case ORBIS_NET_SO_PRIORITY:
        if (ReadIntegerOption(optval, optlen, &value) < 0) {
            return -1;
        }
        integer_socket_options[optname] = value;
        if (optname == ORBIS_NET_SO_NBIO) {
            std::lock_guard receive_lock(receive_mutex);
            sockopt_so_nbio = value;
        } else if (optname == ORBIS_NET_SO_USECRYPTO) {
            sockopt_so_usecrypto = value;
        } else if (optname == ORBIS_NET_SO_USESIGNATURE) {
            sockopt_so_usesignature = value;
        }
        return 0;
    default:
        // For the first emulator-to-emulator PoC, remember that an option was requested
        // but do not fail the title merely because the Sony-specific behavior is absent.
        LOG_WARNING(Lib_Net, "P2P setsockopt opt={:#x} accepted as no-op", optname);
        return 0;
    }
}

int P2PSocket::GetSocketOptions(int level, int optname, void* optval, u32* optlen) {
    if (level != ORBIS_NET_SOL_SOCKET) {
        return FailWith(ORBIS_NET_ENOPROTOOPT);
    }

    switch (optname) {
    case ORBIS_NET_SO_RCVBUF: {
        std::lock_guard lock(receive_mutex);
        return WriteIntegerOption(optval, optlen, static_cast<int>(receive_budget.limit));
    }
    case ORBIS_NET_SO_NBIO:
        return WriteIntegerOption(optval, optlen, sockopt_so_nbio);
    case ORBIS_NET_SO_USECRYPTO:
        return WriteIntegerOption(optval, optlen, sockopt_so_usecrypto);
    case ORBIS_NET_SO_USESIGNATURE:
        return WriteIntegerOption(optval, optlen, sockopt_so_usesignature);
    case ORBIS_NET_SO_TYPE:
        return WriteIntegerOption(optval, optlen, socket_type);
    case ORBIS_NET_SO_ERROR:
    case ORBIS_NET_SO_ERROR_EX:
        return WriteIntegerOption(optval, optlen, 0);
    default:
        if (const auto it = integer_socket_options.find(optname);
            it != integer_socket_options.end()) {
            return WriteIntegerOption(optval, optlen, it->second);
        }
        return FailWith(ORBIS_NET_ENOPROTOOPT);
    }
}

int P2PSocket::Bind(const OrbisNetSockaddr* addr, u32 addrlen) {
    if (socket_type != ORBIS_NET_SOCK_DGRAM_P2P) {
        return FailWith(ORBIS_NET_EOPNOTSUPP);
    }
    if (addr == nullptr) {
        return FailWith(ORBIS_NET_EFAULT);
    }
    if (addrlen < sizeof(OrbisNetSockaddrIn)) {
        return FailWith(ORBIS_NET_EINVAL);
    }

    const auto* in = reinterpret_cast<const OrbisNetSockaddrIn*>(addr);
    if (in->sin_family != ORBIS_NET_AF_INET) {
        return FailWith(ORBIS_NET_EAFNOSUPPORT);
    }
    if (!EnsureP2PTransport()) {
        return FailWith(ORBIS_NET_ENETDOWN);
    }

    std::lock_guard lock(m_mutex);
    if (!valid) {
        return FailWith(ORBIS_NET_EBADF);
    }
    if (bound) {
        return FailWith(ORBIS_NET_EINVAL);
    }

    u16 actual_vport = 0;
    if (!P2PTransport::Instance().RegisterSocket(this, in->sin_vport, &actual_vport)) {
        return FailWith(ORBIS_NET_EADDRINUSE);
    }

    local_addr = *in;
    local_addr.sin_len = sizeof(OrbisNetSockaddrIn);
    local_addr.sin_family = ORBIS_NET_AF_INET;
    local_addr.sin_port = htons(P2PTransport::Instance().PhysicalPort());
    local_addr.sin_vport = actual_vport;
    bound = true;

    LOG_INFO(Lib_Net, "P2P bind: physical_port={} virtual_port={}",
             P2PTransport::Instance().PhysicalPort(), ntohs(local_addr.sin_vport));
    return 0;
}

int P2PSocket::Listen(int backlog) {
    LOG_WARNING(Lib_Net, "P2P STREAM listen not implemented (backlog={})", backlog);
    return FailWith(ORBIS_NET_EOPNOTSUPP);
}

int P2PSocket::SendMessage(const OrbisNetMsghdr* msg, int flags) {
    if (msg == nullptr || msg->msg_iovlen < 0) {
        return FailWith(ORBIS_NET_EINVAL);
    }

    size_t total = 0;
    for (int i = 0; i < msg->msg_iovlen; ++i) {
        total += static_cast<size_t>(msg->msg_iov[i].iov_len);
        if (total > kMaxP2PPayload || total > std::numeric_limits<u32>::max()) {
            return FailWith(ORBIS_NET_EMSGSIZE);
        }
    }

    std::vector<u8> payload(total);
    size_t offset = 0;
    for (int i = 0; i < msg->msg_iovlen; ++i) {
        const auto len = static_cast<size_t>(msg->msg_iov[i].iov_len);
        if (len != 0) {
            std::memcpy(payload.data() + offset, msg->msg_iov[i].iov_base, len);
        }
        offset += len;
    }

    return SendPacket(payload.data(), static_cast<u32>(payload.size()), flags,
                      reinterpret_cast<const OrbisNetSockaddr*>(msg->msg_name), msg->msg_namelen);
}

int P2PSocket::SendPacket(const void* msg, u32 len, int flags, const OrbisNetSockaddr* to,
                          u32 tolen) {
    if (socket_type != ORBIS_NET_SOCK_DGRAM_P2P) {
        return FailWith(ORBIS_NET_EOPNOTSUPP);
    }
    if (msg == nullptr && len != 0) {
        return FailWith(ORBIS_NET_EFAULT);
    }
    if (len > kMaxP2PPayload) {
        return FailWith(ORBIS_NET_EMSGSIZE);
    }
    if (!EnsureP2PTransport()) {
        return FailWith(ORBIS_NET_ENETDOWN);
    }

    std::lock_guard lock(m_mutex);
    if (!valid) {
        return FailWith(ORBIS_NET_EBADF);
    }

    // UDP permits implicit local binding. Give an unbound guest socket an ephemeral vport.
    if (!bound) {
        u16 actual_vport = 0;
        if (!P2PTransport::Instance().RegisterSocket(this, 0, &actual_vport)) {
            return FailWith(ORBIS_NET_EADDRINUSE);
        }
        local_addr = {};
        local_addr.sin_len = sizeof(local_addr);
        local_addr.sin_family = ORBIS_NET_AF_INET;
        local_addr.sin_port = htons(P2PTransport::Instance().PhysicalPort());
        local_addr.sin_vport = actual_vport;
        bound = true;
    }

    OrbisNetSockaddrIn target{};
    if (to != nullptr) {
        if (tolen < sizeof(OrbisNetSockaddrIn)) {
            return FailWith(ORBIS_NET_EINVAL);
        }
        target = *reinterpret_cast<const OrbisNetSockaddrIn*>(to);
        if (target.sin_family != ORBIS_NET_AF_INET) {
            return FailWith(ORBIS_NET_EAFNOSUPPORT);
        }
    } else {
        if (!connected) {
            return FailWith(ORBIS_NET_ENOTCONN);
        }
        target = peer_addr;
    }

    const int rc = P2PTransport::Instance().SendGameFrame(local_addr.sin_vport, target.sin_vport, msg, len,
                                                          target.sin_addr, target.sin_port);
    if (rc < 0) {
        return FailWith(ORBIS_NET_EHOSTUNREACH);
    }
    P2PTransport::Instance().NoteGamePeer(target.sin_addr, target.sin_port);
    NetStat(0, msg, len);

    LOG_TRACE(Lib_Net, "P2P TX {} bytes vport {} -> {} dst={:#x}:{}", len,
              ntohs(local_addr.sin_vport), ntohs(target.sin_vport), target.sin_addr,
              ntohs(target.sin_port));
    return rc;
}

int P2PSocket::ReceiveMessage(OrbisNetMsghdr* msg, int flags) {
    if (msg == nullptr || msg->msg_iovlen < 0) {
        return FailWith(ORBIS_NET_EINVAL);
    }

    size_t capacity = 0;
    for (int i = 0; i < msg->msg_iovlen; ++i) {
        capacity += static_cast<size_t>(msg->msg_iov[i].iov_len);
        if (capacity > std::numeric_limits<u32>::max()) {
            return FailWith(ORBIS_NET_EMSGSIZE);
        }
    }

    std::vector<u8> payload(capacity);
    u32 name_len = msg->msg_namelen;
    const int rc = ReceivePacket(payload.data(), static_cast<u32>(payload.size()), flags,
                                 reinterpret_cast<OrbisNetSockaddr*>(msg->msg_name),
                                 msg->msg_name != nullptr ? &name_len : nullptr);
    if (rc < 0) {
        return rc;
    }
    msg->msg_namelen = name_len;
    msg->msg_flags = 0;

    size_t remaining = static_cast<size_t>(rc);
    size_t offset = 0;
    for (int i = 0; i < msg->msg_iovlen && remaining != 0; ++i) {
        const size_t amount =
            std::min<size_t>(remaining, static_cast<size_t>(msg->msg_iov[i].iov_len));
        if (amount != 0) {
            std::memcpy(msg->msg_iov[i].iov_base, payload.data() + offset, amount);
        }
        offset += amount;
        remaining -= amount;
    }
    return rc;
}

int P2PSocket::ReceivePacket(void* buf, u32 len, int flags, OrbisNetSockaddr* from, u32* fromlen) {
    if (buf == nullptr && len != 0) {
        return FailWith(ORBIS_NET_EFAULT);
    }

    std::unique_lock lock(receive_mutex);
    while (receive_queue.empty() && valid) {
        if (sockopt_so_nbio != 0 || (flags & ORBIS_NET_MSG_DONTWAIT) != 0) {
            return FailWith(ORBIS_NET_EWOULDBLOCK);
        }
        receive_cv.wait(lock);
    }

    if (!valid) {
        return FailWith(ORBIS_NET_EBADF);
    }

    const P2PDatagram& packet = receive_queue.front();
    const u32 amount = static_cast<u32>(std::min<size_t>(len, packet.payload.size()));
    if (amount != 0) {
        std::memcpy(buf, packet.payload.data(), amount);
    }

    if (from != nullptr && fromlen != nullptr) {
        if (*fromlen < sizeof(OrbisNetSockaddrIn)) {
            return FailWith(ORBIS_NET_EINVAL);
        }
        auto* out = reinterpret_cast<OrbisNetSockaddrIn*>(from);
        *out = {};
        out->sin_len = sizeof(OrbisNetSockaddrIn);
        out->sin_family = ORBIS_NET_AF_INET;
        out->sin_addr = packet.source_addr;
        out->sin_port = packet.source_port;
        out->sin_vport = packet.source_vport;
        *fromlen = sizeof(OrbisNetSockaddrIn);
    }

    const bool peek = (flags & ORBIS_NET_MSG_PEEK) != 0;
    const bool peek_len =
        (flags & ORBIS_NET_MSG_PEEKLEN) == static_cast<int>(ORBIS_NET_MSG_PEEKLEN);
    const int result =
        peek_len ? static_cast<int>(packet.payload.size()) : static_cast<int>(amount);

    if (!peek) {
        receive_budget.bytes -= packet.payload.size();
        receive_queue.pop_front();
#ifdef _WIN32
        if (receive_queue.empty() && IsValidSocket(readiness_fd)) {
            char signal = 0;
            (void)::recv(readiness_fd, &signal, sizeof(signal), 0);
        }
#elif defined(__linux__)
        if (receive_queue.empty() && readiness_fd >= 0) {
            u64 event_count = 0;
            (void)::read(readiness_fd, &event_count, sizeof(event_count));
        }
#endif
    }

    return result;
}

SocketPtr P2PSocket::Accept(OrbisNetSockaddr* addr, u32* addrlen) {
    LOG_WARNING(Lib_Net, "P2P STREAM accept not implemented");
    *Libraries::Kernel::__Error() = ORBIS_NET_EOPNOTSUPP;
    return nullptr;
}

int P2PSocket::Connect(const OrbisNetSockaddr* addr, u32 namelen) {
    if (socket_type != ORBIS_NET_SOCK_DGRAM_P2P) {
        return FailWith(ORBIS_NET_EOPNOTSUPP);
    }
    if (addr == nullptr) {
        return FailWith(ORBIS_NET_EFAULT);
    }
    if (namelen < sizeof(OrbisNetSockaddrIn)) {
        return FailWith(ORBIS_NET_EINVAL);
    }

    const auto* in = reinterpret_cast<const OrbisNetSockaddrIn*>(addr);
    if (in->sin_family != ORBIS_NET_AF_INET) {
        return FailWith(ORBIS_NET_EAFNOSUPPORT);
    }
    if (!EnsureP2PTransport()) {
        return FailWith(ORBIS_NET_ENETDOWN);
    }

    std::lock_guard lock(m_mutex);
    peer_addr = *in;
    connected = true;
    return 0;
}

int P2PSocket::GetSocketAddress(OrbisNetSockaddr* name, u32* namelen) {
    if (name == nullptr || namelen == nullptr) {
        return FailWith(ORBIS_NET_EFAULT);
    }
    if (*namelen < sizeof(OrbisNetSockaddrIn)) {
        return FailWith(ORBIS_NET_EINVAL);
    }

    auto out = local_addr;
    out.sin_len = sizeof(out);
    out.sin_family = ORBIS_NET_AF_INET;
    if (!bound && EnsureP2PTransport()) {
        out.sin_port = htons(GetP2PConfiguredPort());
    }
    std::memcpy(name, &out, sizeof(out));
    *namelen = sizeof(out);
    return 0;
}

int P2PSocket::GetPeerName(OrbisNetSockaddr* addr, u32* namelen) {
    if (!connected) {
        return FailWith(ORBIS_NET_ENOTCONN);
    }
    if (addr == nullptr || namelen == nullptr) {
        return FailWith(ORBIS_NET_EFAULT);
    }
    if (*namelen < sizeof(OrbisNetSockaddrIn)) {
        return FailWith(ORBIS_NET_EINVAL);
    }
    std::memcpy(addr, &peer_addr, sizeof(peer_addr));
    *namelen = sizeof(peer_addr);
    return 0;
}

int P2PSocket::fstat(Libraries::Kernel::OrbisKernelStat* stat) {
    LOG_DEBUG(Lib_Net, "P2P fstat called");
    return 0;
}

void P2PSocket::EnqueuePacket(u32 addr, u16 port, u16 vport, const u8* payload, size_t size) {
    std::lock_guard lock(receive_mutex);
    if (!valid || !receive_budget.CanQueue(receive_queue.size(), size)) {
        return;
    }

    const bool was_empty = receive_queue.empty();
    P2PDatagram packet{};
    packet.source_addr = addr;
    packet.source_port = port;
    packet.source_vport = vport;
    packet.payload.assign(payload, payload + size);
    NetStat(1, payload, size);
    LOG_TRACE(Lib_Net, "P2P RX {} bytes vport {} <- {} src={:#x}:{}", packet.payload.size(),
              ntohs(local_addr.sin_vport), ntohs(packet.source_vport), packet.source_addr,
              ntohs(packet.source_port));
    receive_queue.push_back(std::move(packet));
    receive_budget.bytes += size;

#ifdef _WIN32
    if (was_empty && IsValidSocket(readiness_signal_fd)) {
        constexpr char signal = 1;
        if (::send(readiness_signal_fd, &signal, sizeof(signal), 0) < 0) {
            LOG_WARNING(Lib_Net, "P2P readiness signal failed error={}", LastSocketError());
        }
    }
#elif defined(__linux__)
    if (was_empty && readiness_fd >= 0) {
        const u64 one = 1;
        (void)::write(readiness_fd, &one, sizeof(one));
    }
#endif
    receive_cv.notify_all();
}

#ifdef BBVR_LOCAL_RELAY_TEST
bool UdpRelay::InstallLoopback(u16 peer, u16 server, const Id& id, Byte side, const Key& auth,
                               const Key& content, bool block_direct) {
    auto& transport = P2PTransport::Instance();
    return transport.Start() && transport.LoopbackOnly() &&
           transport.test_routes.Install(transport.PhysicalPort(), peer, server, id, side,
                                         auth, content, block_direct);
}
#endif

bool Direct::Start(Handler handler, bool ipv6) {
    return P2PTransport::Instance().StartDirect(handler, ipv6);
}

int Direct::Send(Endpoint target, const u8* data, size_t size) {
    if (NetTestDirectCut()) {
        return static_cast<int>(size); // (tests: the direct path is blocked)
    }
    return P2PTransport::Instance().SendDatagram(target, data, size,
                                                Receive::direct_sends.Classify(data, size));
}

Direct::Route Direct::Install(Endpoint logical, Endpoint physical, const Route& previous) {
    return direct_routes.Install(logical, physical, previous);
}

Direct::Counts Direct::Snapshot() {
    return {received_probes.load(), received_checks.load(), received_signaling.load(),
            send_errors.load(), activation_in.load(), offer_in.load(), activation_sent.load(),
            offer_sent.load(), activation_errors.load(), offer_errors.load(), queue_drops.load(),
            unverified_v6.load(), no_owner.load(), no_link.load(), pinned_mismatch.load()};
}

u16 GetP2PConfiguredPort() {
    return P2PTransport::Instance().PhysicalPort();
}

u32 GetP2PAdvertisedAddr() {
    auto* netinfo = Common::Singleton<NetUtil::NetUtilInternal>::Instance();
    return netinfo->GetExternalIp();
}

bool EnsureP2PTransport() {
    return P2PTransport::Instance().Start();
}

bool P2PTransportIsReady() {
    return P2PTransport::Instance().IsReady();
}

int P2PSignalingSendTo(const void* data, u32 len, u32 dest_addr, u16 dest_port) {
    return P2PTransport::Instance().SendInternal(data, len, dest_addr, dest_port);
}

int P2PSignalingRecvFrom(void* buf, u32 len, u32* from_addr, u16* from_port) {
    return P2PTransport::Instance().ReceiveInternal(InternalChannel::Signaling, buf, len, from_addr,
                                                    from_port);
}

int P2PControlSendTo(const void* data, u32 len, u32 dest_addr, u16 dest_port) {
    return P2PTransport::Instance().SendInternal(data, len, dest_addr, dest_port);
}

int P2PControlRecvFrom(void* buf, u32 len, u32* from_addr, u16* from_port) {
    return P2PTransport::Instance().ReceiveInternal(InternalChannel::Control, buf, len, from_addr,
                                                    from_port);
}

int P2PMatching2SendTo(const void* data, u32 len, u32 dest_addr, u16 dest_port) {
    return P2PTransport::Instance().SendInternal(data, len, dest_addr, dest_port);
}

int P2PSidePeerList(P2PSidePeerInfo* out, int max) {
    return P2PTransport::Instance().IsReady() ? P2PTransport::Instance().ListSidePeers(out, max) : 0;
}

void P2PSetSideHandler(P2PSideHandler handler) {
    P2PTransport::Instance().SetSideHandler(handler);
}

void P2PSetStunHandler(P2PStunHandler handler) {
    P2PTransport::Instance().SetStunHandler(handler);
}

int P2PSendRaw(const void* data, u32 len, u32 addr_nbo, u16 port_nbo) {
    return P2PTransport::Instance().SendRaw(data, len, addr_nbo, port_nbo);
}

bool P2PIsLoopbackOnly() {
    P2PTransport::Instance().Start();
    return P2PTransport::Instance().LoopbackOnly();
}

int P2PSideSend(const void* data, u32 len) {
    NetStat(2, data, len);
    return P2PTransport::Instance().IsReady() ? P2PTransport::Instance().SendSide(data, len) : 0;
}

int P2PMatching2RecvFrom(void* buf, u32 len, u32* from_addr, u16* from_port) {
    return P2PTransport::Instance().ReceiveInternal(InternalChannel::Matching2, buf, len, from_addr,
                                                    from_port);
}

} // namespace Libraries::Net
