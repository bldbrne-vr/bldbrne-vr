// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstring>
#include <mutex>
#include <optional>
#include <random>
#include <span>
#include <string_view>
#include <thread>

#include "common/logging/log.h"
#include "common/render_diagnostic.h"
#include "common/scope_exit.h"
#include "common/singleton.h"
#include "core/libraries/error_codes.h"
#include "core/libraries/kernel/process.h"
#include "core/libraries/network/coop_trace.h"
#include "core/libraries/network/direct_route.h"
#include "core/libraries/network/net.h"
#include "core/libraries/network/net_util.h"
#include "core/libraries/np/np_error.h"
#include "core/libraries/np/friends/friends_coop.h"
#include "core/libraries/np/np_signaling/np_signaling_state.h"
#include "core/libraries/np/np_signaling/np_signaling_stubs.h"

namespace {
// log/coop.txt (every build): the direct link between two games, as the co-op notes need it when
// two PCs do not connect (the user, 2026-12-13).
std::string CoopAddr(u32 addr_nbo, u16 port_nbo) {
    const auto* b = reinterpret_cast<const u8*>(&addr_nbo);
    return fmt::format("{}.{}.{}.{}:{}", b[0], b[1], b[2], b[3],
                       static_cast<u16>((port_nbo >> 8) | (port_nbo << 8)));
}
template <typename... Args>
void CoopLink(fmt::format_string<Args...> f, Args&&... args) noexcept {
    try {
        Common::RenderDiagnostic::WriteCoop(
            "direct link: " + fmt::format(f, std::forward<Args>(args)...));
    } catch (...) {
    }
}
} // namespace

namespace Libraries::Np::NpSignaling {

using Libraries::Net::sceNetNtohs;

std::unordered_map<s32, NpSignalingContext> g_contexts;
std::unordered_map<s32, ConnectionInfo> g_connections;
std::unordered_map<CtxNpIdKey, s32, CtxNpIdKeyHash> g_npid_to_conn;
std::unordered_map<s32, PeerNetInfoResult> g_peer_netinfo_results;
std::vector<PendingActivation> g_pending_activations;
u32 g_peer_netinfo_next_id = 1;
u32 g_peak_connection_count = 0;
u32 g_last_assigned_context_id = 0;
u32 g_connection_id_seed = 0;
std::atomic<bool> g_initialized{false};
static std::recursive_mutex g_signaling_mutex;
SignalingMutexGuard::SignalingMutexGuard() : lock(g_signaling_mutex) {}

std::deque<QueuedDispatch> g_dispatch_queue;
std::mutex g_dispatch_mutex;
std::condition_variable g_dispatch_cv;
bool g_dispatch_stop = false;
// One worker owns a callback from dequeue through return. The queue mutex
// protects this record, but is never held across guest code.
static OrbisNpSignalingContextId callback_context = 0;
static std::thread::id callback_thread;

NpCommon::OrbisNpCalloutContext g_callout_ctx{};
bool g_callout_ctx_active = false;

constexpr s64 kHandshakeConnectTimeoutMs = 30'000;
constexpr s64 kHandshakeRetransmitMs = 500;
constexpr s64 kKeepaliveIntervalMs = 45'000;
constexpr s64 kEstablishedLivenessTimeoutMs = 60'000;

static void PS4_SYSV_ABI TimeoutCalloutHandler(u64 arg);
static void PS4_SYSV_ABI StepCalloutHandler(u64 arg);

// A callback can already have been removed from the timer queue and be
// waiting for the signaling lock while the same entry is cancelled or rearmed.
// Tag each arm under this lock so a late callback cannot consume its successor.
static u64 NewCalloutToken(s32 conn_id) {
    static u32 generation = 0;
    return (static_cast<u64>(++generation) << 32) | static_cast<u32>(conn_id);
}

static void ArmTimeoutCalloutLocked(ConnectionInfo& ci, s64 delay_us) {
    if (!g_callout_ctx_active) {
        return;
    }
    if (ci.timeout_callout_armed) {
        u32 removed = 0;
        NpCommon::sceNpCalloutStopOnCtx(&g_callout_ctx, &ci.timeout_callout, &removed);
        ci.timeout_callout_armed = false;
    }
    ci.timeout_callout_armed = NpCommon::sceNpCalloutStartOnCtx64(
        &g_callout_ctx, &ci.timeout_callout, delay_us,
        reinterpret_cast<u64>(&TimeoutCalloutHandler), NewCalloutToken(ci.conn_id)) == 0;
}

static void CancelTimeoutCalloutLocked(ConnectionInfo& ci) {
    if (ci.timeout_callout_armed) {
        u32 removed = 0;
        NpCommon::sceNpCalloutStopOnCtx(&g_callout_ctx, &ci.timeout_callout, &removed);
        ci.timeout_callout_armed = false;
    }
}

static void ArmStepCalloutLocked(ConnectionInfo& ci, s64 delay_us) {
    if (!g_callout_ctx_active) {
        return;
    }
    if (ci.step_callout_armed) {
        u32 removed = 0;
        NpCommon::sceNpCalloutStopOnCtx(&g_callout_ctx, &ci.step_callout, &removed);
        ci.step_callout_armed = false;
    }
    ci.step_callout_armed = NpCommon::sceNpCalloutStartOnCtx64(
        &g_callout_ctx, &ci.step_callout, delay_us,
        reinterpret_cast<u64>(&StepCalloutHandler), NewCalloutToken(ci.conn_id)) == 0;
}

static void CancelStepCalloutLocked(ConnectionInfo& ci) {
    if (ci.step_callout_armed) {
        u32 removed = 0;
        NpCommon::sceNpCalloutStopOnCtx(&g_callout_ctx, &ci.step_callout, &removed);
        ci.step_callout_armed = false;
    }
}

static void CancelAllCalloutsLocked(ConnectionInfo& ci) {
    CancelTimeoutCalloutLocked(ci);
    CancelStepCalloutLocked(ci);
}

bool DetachSignalingTimers() {
    SignalingMutexGuard lock;
    if (!g_callout_ctx_active)
        return false;
    for (auto& [id, peer] : g_connections)
        CancelAllCalloutsLocked(peer);
    g_callout_ctx_active = false;
    return true;
}

void ArmConnectTimeoutLocked(OrbisNpSignalingConnectionId conn_id) {
    const auto it = g_connections.find(conn_id);
    if (it == g_connections.end()) {
        return;
    }
    ArmTimeoutCalloutLocked(it->second, kHandshakeConnectTimeoutMs * 1000);
}

void ClearLingerAndTimeoutLocked(OrbisNpSignalingConnectionId conn_id) {
    const auto it = g_connections.find(conn_id);
    if (it == g_connections.end()) {
        return;
    }
    auto& ci = it->second;
    // A repeated activate while connecting must not cancel the handshake deadline.
    if (ci.state == ConnState::Established && ci.deactivate_lingering) {
        ci.deactivate_lingering = false;
        CancelTimeoutCalloutLocked(ci);
        ci.resume_check = true;
        // Deactivation stopped the periodic check. Probe promptly on reuse.
        ArmStepCalloutLocked(ci, kHandshakeRetransmitMs * 1000);
    }
}

long long NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

s64 NowUs() {
    return std::chrono::duration_cast<std::chrono::microseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

static std::string_view OnlineIdView(const OrbisNpOnlineId& id) {
    const std::string_view field(id.data, ORBIS_NP_ONLINEID_MAX_LENGTH);
    return field.substr(0, field.find('\0'));
}

std::string OnlineIdToString(const OrbisNpOnlineId& online_id_in) {
    return std::string(OnlineIdView(online_id_in));
}

std::string OnlineIdFromNpId(const OrbisNpId& np_id) {
    return OnlineIdToString(np_id.handle);
}

OrbisNpId NpIdFromOnlineId(const OrbisNpOnlineId& online_id) {
    OrbisNpId npid{};
    npid.handle = online_id;
    return npid;
}

bool OnlineIdEqualsString(const OrbisNpOnlineId& online_id, std::string_view value) {
    return OnlineIdView(online_id) == value;
}

bool IsValidNpId(const OrbisNpId& np_id) {
    return NpCommon::sceNpIntIsValidOnlineId(&np_id.handle) != 0;
}

s32 NormalizeNpId(const void* np_id, OrbisNpId* out_npid, OrbisNpOnlineId* out_online_id) {
    if (!np_id || !out_npid) {
        return ORBIS_NP_SIGNALING_ERROR_INVALID_ARGUMENT;
    }
    std::memcpy(out_npid, np_id, sizeof(*out_npid));
    if (!IsValidNpId(*out_npid)) {
        return ORBIS_NP_SIGNALING_ERROR_INVALID_ARGUMENT;
    }
    if (out_online_id) {
        *out_online_id = out_npid->handle;
    }
    return ORBIS_OK;
}

CtxNpIdKey MakeCtxNpIdKey(s32 ctx_id, const OrbisNpId& npid) {
    CtxNpIdKey key{};
    key.ctx_id = ctx_id;
    key.npid = npid;
    return key;
}

bool IsContextValidLocked(s32 ctx_id) {
    const auto it = g_contexts.find(ctx_id);
    return it != g_contexts.end() && it->second.active;
}

s32 AllocateContextIdLocked() {
    // A callback can delete itself. Reserve its ID until it actually returns.
    std::lock_guard queue_lock(g_dispatch_mutex);
    u32 candidate = g_last_assigned_context_id + 1;
    if (g_last_assigned_context_id == kMaxSignalingContexts) {
        candidate = 1;
    }
    for (u32 tried = 0; tried < kMaxSignalingContexts; ++tried) {
        if (candidate != static_cast<u32>(callback_context) &&
            !g_contexts.contains(static_cast<s32>(candidate))) {
            g_last_assigned_context_id = candidate;
            return static_cast<s32>(candidate);
        }
        candidate = (candidate == kMaxSignalingContexts) ? 1u : candidate + 1u;
    }
    return -1;
}

s32 AllocateConnectionIdLocked() {
    if (g_connection_id_seed == 0) {
        std::random_device rd;
        const u32 rnd = static_cast<u32>(rd());
        g_connection_id_seed = (rnd / 0x4001u) & 0x7fffu;
        if (g_connection_id_seed == 0) {
            g_connection_id_seed = 1;
        }
    }
    for (int tried = 0; tried <= 0xffff; ++tried) {
        const u32 candidate = g_connection_id_seed;
        g_connection_id_seed = g_connection_id_seed + 1;
        if (g_connection_id_seed == 0 || g_connection_id_seed > 0x7fff) {
            g_connection_id_seed = 1;
        }
        if (candidate != 0 &&
            g_connections.find(static_cast<s32>(candidate)) == g_connections.end()) {
            return static_cast<s32>(candidate);
        }
    }
    return -1;
}

void RemoveConnectionLocked(s32 conn_id) {
    const auto it = g_connections.find(conn_id);
    if (it == g_connections.end()) {
        return;
    }
    CancelAllCalloutsLocked(it->second);
    const auto map_key = MakeCtxNpIdKey(it->second.ctx_id, it->second.npid);
    auto key_it = g_npid_to_conn.find(map_key);
    if (key_it != g_npid_to_conn.end() && key_it->second == conn_id) {
        g_npid_to_conn.erase(key_it);
    }
    g_connections.erase(it);
}

const char* SignalingEventName(u32 event_type) {
    switch (event_type) {
    case ORBIS_NP_SIGNALING_EVENT_DEAD:
        return "DEAD";
    case ORBIS_NP_SIGNALING_EVENT_ESTABLISHED:
        return "ESTABLISHED";
    case ORBIS_NP_SIGNALING_EVENT_NETINFO_ERROR:
        return "NETINFO_ERROR";
    case ORBIS_NP_SIGNALING_EVENT_NETINFO_RESULT:
        return "NETINFO_RESULT";
    case ORBIS_NP_SIGNALING_EVENT_PEER_ACTIVATED:
        return "PEER_ACTIVATED";
    case ORBIS_NP_SIGNALING_EVENT_PEER_DEACTIVATED:
        return "PEER_DEACTIVATED";
    case ORBIS_NP_SIGNALING_EVENT_MUTUAL_ACTIVATED:
        return "MUTUAL_ACTIVATED";
    default:
        return "UNKNOWN";
    }
}

bool ConsumeActivationBudgetLocked(NpSignalingContext& ctx) {
    const s64 now = NowUs();

    s64 budget = ctx.activate_budget_us;
    if (ctx.activate_last_update_us == 0) {
        budget = kActivateBudgetMaxUs;
    } else {
        const s64 elapsed = std::max<s64>(0, now - ctx.activate_last_update_us);
        budget = std::min<s64>(kActivateBudgetMaxUs, budget + elapsed);
    }

    ctx.activate_last_update_us = now;
    ctx.activate_budget_us = budget;

    if (budget < kActivateCooldownUs) {
        return false;
    }

    ctx.activate_budget_us = budget - kActivateCooldownUs;
    return true;
}

bool ConsumeActivationBudgetGatedLocked(NpSignalingContext& ctx) {
    if (ctx.compiled_sdk_version <= 0x16fffff) {
        return true;
    }
    return ConsumeActivationBudgetLocked(ctx);
}

s32 ConnectionStateFromStatus(s32 status) {
    switch (status) {
    case ORBIS_NP_SIGNALING_CONN_STATUS_ACTIVE:
        return 10;
    case ORBIS_NP_SIGNALING_CONN_STATUS_PENDING:
        return 1;
    default:
        return 0;
    }
}

u32 CaptureCompiledSdkVersion() {
    s32 ver = 0;
    if (Libraries::Kernel::sceKernelGetCompiledSdkVersion(&ver) < 0) {
        return 0;
    }
    return static_cast<u32>(ver);
}

u32 ParseIpv4Nbo(const std::string& dotted) {
    u32 octets[4] = {0, 0, 0, 0};
    int idx = 0;
    u32 cur = 0;
    bool any_digit = false;
    for (const char c : dotted) {
        if (c >= '0' && c <= '9') {
            cur = cur * 10 + static_cast<u32>(c - '0');
            if (cur > 255) {
                return 0;
            }
            any_digit = true;
        } else if (c == '.') {
            if (!any_digit || idx >= 3) {
                return 0;
            }
            octets[idx++] = cur;
            cur = 0;
            any_digit = false;
        } else {
            return 0;
        }
    }
    if (!any_digit || idx != 3) {
        return 0;
    }
    octets[3] = cur;
    return octets[0] | (octets[1] << 8) | (octets[2] << 16) | (octets[3] << 24);
}

namespace {

s32 AverageProbeRtt(const ConnectionInfo& ci) {
    s64 sum = 0;
    s32 count = 0;
    for (const s32 sample : ci.probe_rtt_samples) {
        if (sample > 0) {
            sum += sample;
            ++count;
        }
    }
    if (count == 0) {
        return 0;
    }
    return static_cast<s32>(sum / count);
}

s32 ProbeLossPercent(const ConnectionInfo& ci) {
    s32 zero_samples = 0;
    s32 present_samples = 0;
    for (const s32 sample : ci.probe_rtt_samples) {
        if (sample != -1) {
            ++present_samples;
            if (sample == 0) {
                ++zero_samples;
            }
        }
    }
    if (present_samples == 0) {
        return 0;
    }
    return static_cast<s16>((zero_samples * 100) / present_samples);
}

} // namespace

s32 GetConnectionInfoInternal(s32 ctx_id, s32 conn_id, s32 info_code, void* out_a, void* out_b) {
    if (!IsContextValidLocked(ctx_id)) {
        return ORBIS_NP_SIGNALING_ERROR_CTX_NOT_FOUND;
    }

    const auto it = g_connections.find(conn_id);
    if (it == g_connections.end() || it->second.ctx_id != ctx_id) {
        return ORBIS_NP_SIGNALING_ERROR_CONN_NOT_FOUND;
    }

    const ConnectionInfo& ci = it->second;
    const s32 state = ConnectionStateFromStatus(ci.status);
    const bool established = state == 10;

    s32 result = ORBIS_NP_SIGNALING_ERROR_INVALID_ARGUMENT;

    switch (info_code) {
    case ORBIS_NP_SIGNALING_CONN_INFO_RTT: {
        if (!established) {
            return ORBIS_NP_SIGNALING_ERROR_CONN_IN_PROGRESS;
        }
        const s32 avg = AverageProbeRtt(ci);
        if (out_a) {
            *reinterpret_cast<s32*>(out_a) = avg;
        }
        if (out_b) {
            *reinterpret_cast<u32*>(out_b) = static_cast<u32>(avg);
        }
        result = ORBIS_OK;
        break;
    }
    case ORBIS_NP_SIGNALING_CONN_INFO_BANDWIDTH: {
        if (!established) {
            return ORBIS_NP_SIGNALING_ERROR_CONN_IN_PROGRESS;
        }
        if (out_a) {
            *reinterpret_cast<u32*>(out_a) = ci.echo_derived_value;
        }
        if (out_b) {
            *reinterpret_cast<u32*>(out_b) = ci.echo_derived_value;
        }
        result = ORBIS_OK;
        break;
    }
    case ORBIS_NP_SIGNALING_CONN_INFO_PEER_NP_ID: {
        if (out_a) {
            std::memcpy(out_a, &ci.npid, sizeof(ci.npid));
            result = ORBIS_OK;
        } else {
            result = ORBIS_NP_SIGNALING_ERROR_INVALID_ARGUMENT;
        }
        break;
    }
    case ORBIS_NP_SIGNALING_CONN_INFO_PEER_ADDR: {
        if (!established) {
            return ORBIS_NP_SIGNALING_ERROR_CONN_IN_PROGRESS;
        }
        if (out_a) {
            *reinterpret_cast<u32*>(out_a) = ci.addr;
            *reinterpret_cast<u16*>(reinterpret_cast<u8*>(out_a) + 4) = ci.port;
        }
        if (out_b) {
            *reinterpret_cast<u32*>(out_b) = ci.addr;
            *reinterpret_cast<u16*>(reinterpret_cast<u8*>(out_b) + 4) = ci.port;
        }
        result = ORBIS_OK;
        break;
    }
    case ORBIS_NP_SIGNALING_CONN_INFO_MAPPED_ADDR: {
        if (!established) {
            return ORBIS_NP_SIGNALING_ERROR_CONN_IN_PROGRESS;
        }
        if (out_a) {
            *reinterpret_cast<u32*>(out_a) = ci.local_addr;
            *reinterpret_cast<u16*>(reinterpret_cast<u8*>(out_a) + 4) = ci.local_port;
        }
        if (out_b) {
            *reinterpret_cast<u32*>(out_b) = ci.local_addr;
            *reinterpret_cast<u16*>(reinterpret_cast<u8*>(out_b) + 4) = ci.local_port;
        }
        result = ORBIS_OK;
        break;
    }
    case ORBIS_NP_SIGNALING_CONN_INFO_PACKET_LOSS: {
        if (!established) {
            return ORBIS_NP_SIGNALING_ERROR_CONN_IN_PROGRESS;
        }
        const s32 loss = ProbeLossPercent(ci);
        if (out_a) {
            *reinterpret_cast<s32*>(out_a) = loss;
        }
        if (out_b) {
            *reinterpret_cast<u32*>(out_b) = static_cast<u32>(loss);
        }
        result = ORBIS_OK;
        break;
    }
    case ORBIS_NP_SIGNALING_CONN_INFO_PEER_ADDRESS_A: {
        if (out_a) {
            result = ORBIS_NP_SIGNALING_ERROR_INVALID_ARGUMENT;
            break;
        }
        if (out_b) {
            const auto ctx_it = g_contexts.find(ctx_id);
            if (ctx_it != g_contexts.end() &&
                (ctx_it->second.account_id != 0 || ctx_it->second.platform_type != 0)) {
                auto* pair = reinterpret_cast<OrbisNpSignalingAccountPlatformPair*>(out_b);
                pair->accountId = ctx_it->second.account_id;
                pair->platformType = ctx_it->second.platform_type;
                pair->_pad_0c = 0;
                result = ORBIS_OK;
            } else {
                result = ORBIS_NP_SIGNALING_ERROR_CONN_IN_PROGRESS;
            }
        }
        break;
    }
    default:
        result = ORBIS_NP_SIGNALING_ERROR_INVALID_ARGUMENT;
        break;
    }

    return result;
}

void SnapshotConnectionStatisticsLocked(u32* out_peak, u32* out_active, u32* out_transient,
                                        u32* out_established) {
    u32 transient = 0;
    u32 established = 0;
    for (const auto& [cid, ci] : g_connections) {
        const s32 state = ConnectionStateFromStatus(ci.status);
        if (state == 10) {
            ++established;
        } else if (state != 0) {
            ++transient;
        }
    }
    const u32 active = transient + established;
    if (active > g_peak_connection_count) {
        g_peak_connection_count = active;
    }
    if (out_peak) {
        *out_peak = g_peak_connection_count;
    }
    if (out_active) {
        *out_active = active;
    }
    if (out_transient) {
        *out_transient = transient;
    }
    if (out_established) {
        *out_established = established;
    }
}

OrbisNpSignalingRequestId StagePeerNetInfoResultLocked(OrbisNpSignalingContextId ctx_id) {
    const OrbisNpSignalingRequestId req_id =
        kPeerNetInfoRequestIdPrefix | (g_peer_netinfo_next_id++);

    PeerNetInfoResult result{};
    result.ctx_id = ctx_id;
    result.conn_id = static_cast<OrbisNpSignalingConnectionId>(req_id);
    auto* netinfo = Common::Singleton<NetUtil::NetUtilInternal>::Instance();
    result.external_ipv4 = netinfo->GetExternalIp();
    result.nat_route_kind = static_cast<u32>(netinfo->GetNatType());
    g_peer_netinfo_results[result.conn_id] = result;
    return req_id;
}

bool TakePeerNetInfoResultLocked(OrbisNpSignalingContextId ctx_id, s32 req_or_conn_id,
                                 PeerNetInfoResult* out) {
    const auto it = g_peer_netinfo_results.find(req_or_conn_id);
    if (it == g_peer_netinfo_results.end() || it->second.ctx_id != ctx_id) {
        return false;
    }
    if (out) {
        *out = it->second;
    }
    g_peer_netinfo_results.erase(it);
    return true;
}

bool DropPeerNetInfoResultLocked(OrbisNpSignalingContextId ctx_id, s32 req_or_conn_id) {
    return TakePeerNetInfoResultLocked(ctx_id, req_or_conn_id, nullptr);
}

void RecordRttSampleLocked(OrbisNpSignalingConnectionId conn_id, s32 rtt_us) {
    const auto it = g_connections.find(conn_id);
    if (it == g_connections.end()) {
        return;
    }
    ConnectionInfo& ci = it->second;
    const u32 idx = ci.probe_sample_write_index % ConnectionInfo::kProbeSampleCount;
    ci.probe_rtt_samples[idx] = rtt_us;
    ci.probe_sample_write_index = idx + 1;
}

namespace {
SignalingHandshake MakeHandshakeLocked(const ConnectionInfo& ci, HandshakeKind kind);
}

void SendEchoPings() {
    constexpr s64 kEchoIntervalUs = 1'000'000;

    struct PingTarget {
        s32 conn_id;
        u32 addr;
        u16 port;
        std::optional<SignalingHandshake> retry;
    };
    // The usual party has at most two partners. Keep its snapshots on the
    // worker stack and allow larger groups or lingering links to spill over.
    std::array<PingTarget, 2> local;
    std::vector<PingTarget> overflow;
    std::span<PingTarget> targets = local;
    size_t count = 0;
    s64 now;
    {
        SignalingMutexGuard lock;
        if (g_connections.size() > local.size()) {
            overflow.resize(g_connections.size());
            targets = overflow;
        }
        now = NowUs();
        for (auto& [cid, ci] : g_connections) {
            if (ci.status != ORBIS_NP_SIGNALING_CONN_STATUS_ACTIVE || ci.addr == 0 ||
                ci.port == 0) {
                continue;
            }
            if (ci.last_echo_ping_us != 0 && now - ci.last_echo_ping_us < kEchoIntervalUs) {
                continue;
            }
            ci.last_echo_ping_us = now;
            auto& target = targets[count++];
            target.conn_id = cid;
            target.addr = ci.addr;
            target.port = ci.port;

            // A brief outage can swallow both players' 45 s checks. Use
            // the existing ping tick for one retry before the next check
            // would expire the link. Only a valid response renews liveness.
            if (ci.check_nonce && !ci.check_retried && !ci.deactivate_lingering &&
                now - ci.last_peer_rx_us >= kKeepaliveIntervalMs * 1000 &&
                now - ci.last_handshake_send_us >= kSigPingMs * 1000 && Friends::Enabled()) {
                target.retry = MakeHandshakeLocked(ci, HandshakeKind::Check);
                target.retry->nonce = ci.check_nonce;
                ci.check_retried = true;
                ci.last_handshake_send_us = now;
            }
        }
    }

    for (const auto& t : targets.first(count)) {
        SignalingEchoPing ping{};
        ping.conn_id = static_cast<u32>(t.conn_id);
        ping.send_ts_us = static_cast<u64>(now);
        Stubs::SignalingSendTo(&ping, sizeof(ping), t.addr, t.port);
        if (t.retry)
            Stubs::SignalingSendTo(&*t.retry, sizeof(*t.retry), t.addr, t.port);
    }
}

static s32 StatusFromState(ConnState state) {
    if (state == ConnState::Established) {
        return ORBIS_NP_SIGNALING_CONN_STATUS_ACTIVE;
    }
    if (state == ConnState::Inactive) {
        return ORBIS_NP_SIGNALING_CONN_STATUS_INACTIVE;
    }
    return ORBIS_NP_SIGNALING_CONN_STATUS_PENDING;
}

static void SetConnStateLocked(ConnectionInfo& ci, ConnState new_state) {
    if (ci.state != new_state) {
        switch (new_state) {
        case ConnState::Inactive: Net::Trace::Note("link inactive"); break;
        case ConnState::SendingOffer: Net::Trace::Note("sending offer"); break;
        case ConnState::WaitOffer: Net::Trace::Note("waiting for offer"); break;
        case ConnState::ConnCheck: Net::Trace::Note("checking link"); break;
        case ConnState::SendingAccept: Net::Trace::Note("sending accept"); break;
        case ConnState::WaitAccept: Net::Trace::Note("waiting for accept"); break;
        case ConnState::Established: Net::Trace::Note("link established"); break;
        }
    }
    ci.state = new_state;
    ci.status = StatusFromState(new_state);
}

static void StageBasicCallbackLocked(const NpSignalingContext& ctx, s32 ctx_id, s32 conn_id,
                                     s32 event_type, s32 event_data) {
    if (!ctx.callback) {
        return;
    }
    QueuedDispatch dispatch;
    dispatch.ctx_id = ctx_id;
    dispatch.conn_id = conn_id;
    dispatch.event_type = static_cast<u32>(event_type);
    dispatch.error_code = static_cast<u32>(event_data);
    dispatch.callback = ctx.callback;
    dispatch.callback_arg = ctx.callback_arg;
    {
        std::lock_guard<std::mutex> dlock(g_dispatch_mutex);
        if (g_dispatch_stop) {
            return;
        }
        g_dispatch_queue.push_back(dispatch);
    }
    g_dispatch_cv.notify_all();
}

void DispatchConnectionEvent(s32 conn_id, s32 event_type, s32 event_data) {
    SignalingMutexGuard lock;
    const auto conn_it = g_connections.find(conn_id);
    if (conn_it == g_connections.end()) {
        return;
    }
    const s32 owner_ctx = conn_it->second.ctx_id;
    const auto ctx_it = g_contexts.find(owner_ctx);
    if (ctx_it != g_contexts.end() && ctx_it->second.active) {
        StageBasicCallbackLocked(ctx_it->second, owner_ctx, conn_id, event_type, event_data);
    }
}

void DispatchPeerActivatedEvent(s32 conn_id) {
    SignalingMutexGuard lock;
    const auto conn_it = g_connections.find(conn_id);
    if (conn_it == g_connections.end()) {
        return;
    }
    const s32 owner_ctx = conn_it->second.ctx_id;
    const auto owner_it = g_contexts.find(owner_ctx);
    const OrbisNpId local_npid =
        owner_it != g_contexts.end() ? owner_it->second.owner_npid : OrbisNpId{};
    for (auto& [cid, ctx] : g_contexts) {
        if (cid == owner_ctx || !ctx.active) {
            continue;
        }
        if (std::memcmp(&ctx.owner_npid, &local_npid, sizeof(local_npid)) == 0) {
            StageBasicCallbackLocked(ctx, cid, conn_id, ORBIS_NP_SIGNALING_EVENT_PEER_ACTIVATED, 0);
        }
    }
}

void CloseConnectionAndDispatchDead(s32 conn_id, s32 error_code) {
    {
        SignalingMutexGuard lock;
        const auto it = g_connections.find(conn_id);
        if (it == g_connections.end() || it->second.state == ConnState::Inactive) {
            return;
        }
        const ConnectionInfo& ci = it->second;
        Net::Trace::Note(error_code == ORBIS_NP_SIGNALING_ERROR_TIMEOUT ? "link timeout" : "link closed");
        CoopLink("'{}' at {} ended ({}); heard from them: {}", OnlineIdToString(ci.online_id),
                 CoopAddr(ci.addr, ci.port),
                 error_code == ORBIS_NP_SIGNALING_ERROR_TIMEOUT ? "timed out"
                 : error_code == ORBIS_NP_SIGNALING_ERROR_TERMINATED_BY_PEER ? "closed by them"
                 : error_code == ORBIS_NP_SIGNALING_ERROR_TERMINATED_BY_MYSELF ? "closed by us"
                                                                            : "ended",
                 ci.last_peer_rx_us != 0 ? "yes" : "no signaling handshake received");
        // Save the remote ID before callbacks can start another connection.
        // Only Friends links learn a peer ID. No record survives context deletion.
        const auto ctx = g_contexts.find(ci.ctx_id);
        if (ci.peer_conn_id && ctx != g_contexts.end()) {
            auto& recent = ctx->second.retired_peers;
            recent[ctx->second.next_retired++ % recent.size()] = {
                ci.online_id, ci.peer_conn_id, NowUs() + kHandshakeConnectTimeoutMs * 1000};
        }

        // Retire the connection and queue its final event under one lock. A
        // concurrent handshake completion must never publish after DEAD.
        RemoveConnectionLocked(conn_id);
        if (ctx != g_contexts.end() && ctx->second.active) {
            StageBasicCallbackLocked(ctx->second, ctx->first, conn_id,
                                     ORBIS_NP_SIGNALING_EVENT_DEAD, error_code);
        }
    }
    LOG_DEBUG(Lib_NpSignaling, "Connection {} -> DEAD (errorCode={:#x})", conn_id,
              static_cast<u32>(error_code));
}

static SignalingControl MakeControlLocked(const ConnectionInfo& ci, ControlKind kind);

void EstablishConnection(s32 conn_id, bool peer_activated_hint) {
    bool first_establish = false;
    bool fire_established = false;
    bool fire_peer_activated = false;
    bool fire_mutual = false;
    SignalingControl established_pkt{};
    bool send_established = false;
    u32 peer_addr = 0;
    u16 peer_port = 0;
    {
        SignalingMutexGuard lock;
        const auto it = g_connections.find(conn_id);
        if (it == g_connections.end()) {
            return;
        }
        ConnectionInfo& ci = it->second;
        if (peer_activated_hint) {
            ci.peer_activated = true;
        }

        if (!ci.established_fired) {
            ci.state = ConnState::Established;
            ci.status = ORBIS_NP_SIGNALING_CONN_STATUS_ACTIVE;
            ci.established_fired = true;
            CancelTimeoutCalloutLocked(ci);
            // Established is a one-way UDP notice. Losing it can leave the
            // remote game waiting for mutual activation on a working link.
            ci.repeat_established = Friends::Enabled() && ci.peer_conn_id && ci.addr && ci.port;
            const auto interval = ci.repeat_established ? kHandshakeRetransmitMs : kKeepaliveIntervalMs;
            ArmStepCalloutLocked(ci, interval * 1000);
            ci.last_peer_rx_us = NowUs();
            first_establish = true;
            CoopLink("'{}' at {} is UP", OnlineIdToString(ci.online_id), CoopAddr(ci.addr, ci.port));

            if (ci.addr != 0 && ci.port != 0) {
                established_pkt = MakeControlLocked(ci, ControlKind::Established);
                send_established = true;
                peer_addr = ci.addr;
                peer_port = ci.port;
            }

            if (!ci.locally_activated && !ci.peer_activated_fired) {
                ci.peer_activated_fired = true;
                fire_peer_activated = true;
            }
        }

        if (ci.locally_activated && ci.state == ConnState::Established &&
            !ci.established_event_fired) {
            ci.established_event_fired = true;
            fire_established = true;
        }

        if (ci.locally_activated && ci.state == ConnState::Established && ci.peer_established &&
            ci.established_sender == ci.peer_conn_id && !ci.mutual_fired) {
            ci.mutual_fired = true;
            fire_mutual = true;
        }
    }

    if (send_established) {
        Stubs::ControlSendTo(&established_pkt, sizeof(established_pkt), peer_addr, peer_port);
    }
    if (first_establish) {
        LOG_DEBUG(Lib_NpSignaling, "Connection {} -> ESTABLISHED ({})", conn_id,
                  fire_established ? "owner" : "answerer/non-owner");
    }
    if (fire_peer_activated) {
        DispatchPeerActivatedEvent(conn_id);
    }
    if (fire_established) {
        DispatchConnectionEvent(conn_id, ORBIS_NP_SIGNALING_EVENT_ESTABLISHED, 0);
    }
    if (fire_mutual) {
        DispatchConnectionEvent(conn_id, ORBIS_NP_SIGNALING_EVENT_MUTUAL_ACTIVATED, 0);
    }
}

void DeactivateConnectionFaithful(s32 conn_id) {
    bool transient_close = false;
    {
        SignalingMutexGuard lock;
        const auto it = g_connections.find(conn_id);
        if (it == g_connections.end()) {
            return;
        }
        ConnectionInfo& ci = it->second;
        if (ci.state == ConnState::Established && ci.deactivate_lingering) {
            return;
        }
        if (ci.state == ConnState::Established) {
            SendControlCloseLocked(ci, ControlReason::Deactivate);
            ci.locally_activated = false;
            ci.deactivate_lingering = true;
            ci.repeat_established = false;
            CancelStepCalloutLocked(ci);
            ArmTimeoutCalloutLocked(ci, 60'000'000);
            LOG_DEBUG(Lib_NpSignaling,
                      "Connection {} deactivated (established) -> 60s keepalive linger before DEAD",
                      conn_id);
        } else {
            // Release a pending invitation immediately. Otherwise it can
            // occupy the remote endpoint until its 30-second timeout.
            if (Friends::Enabled() && ci.addr && ci.port)
                SendControlCloseLocked(ci, ControlReason::Terminate);
            transient_close = true;
        }
    }
    if (transient_close) {
        CloseConnectionAndDispatchDead(conn_id, ORBIS_NP_SIGNALING_ERROR_TERMINATED_BY_MYSELF);
    }
}

void TerminateConnectionFaithful(s32 conn_id) {
    {
        SignalingMutexGuard lock;
        const auto it = g_connections.find(conn_id);
        if (it != g_connections.end()) {
            SendControlCloseLocked(it->second, ControlReason::Terminate);
        }
    }
    CloseConnectionAndDispatchDead(conn_id, ORBIS_NP_SIGNALING_ERROR_TERMINATED_BY_MYSELF);
}

namespace {

// Once the peer answers, keep the source tuple even if the relay expires,
// the password changes or a late packet advertises another mapped address.
static bool AcceptSourceLocked(const ConnectionInfo& ci, const std::string& from,
                               const u8* to, u32 addr, u16 port) {
    const auto ctx = g_contexts.find(ci.ctx_id);
    if (ctx == g_contexts.end() || !ctx->second.active ||
        std::memcmp(ctx->second.owner_online_id.data, to, ORBIS_NP_ONLINEID_MAX_LENGTH)) {
        ++Net::Direct::no_owner;
        Net::Trace::Note("owner inactive or mismatched");
        return false;
    }
    if (ci.peer_activated || ci.last_peer_rx_us || ci.state == ConnState::Established) {
        const bool match = ci.addr == addr && ci.port == port;
        if (!match) {
            ++Net::Direct::pinned_mismatch;
            Net::Trace::Note("pinned source mismatch");
        }
        return match;
    }
    return Friends::KnownSignalSource(from, addr, port);
}

static bool RecentlyRetiredLocked(const ConnectionInfo& ci, u32 from_conn_id) {
    const auto ctx = g_contexts.find(ci.ctx_id);
    if (ctx == g_contexts.end())
        return false;
    for (const auto& old : ctx->second.retired_peers) {
        if (old.id == from_conn_id &&
            !std::memcmp(old.name.data, ci.online_id.data, ORBIS_NP_ONLINEID_MAX_LENGTH) &&
            NowUs() < old.until_us)
            return true;
    }
    return false;
}

// Established may arrive before a sender is known. Keep the proof that
// it knew our ID only if the sender matches the attempt we finally learn.
static void LearnPeerId(ConnectionInfo& ci, u32 sender) {
    if (ci.peer_conn_id == sender)
        return;
    ci.peer_conn_id = sender;
    ci.peer_knows_id = ci.established_addressed && ci.established_sender == sender;
}

static void NotePeerActivationLocked(ConnectionInfo& ci, bool friends, u32 from_conn_id) {
    if (friends && !ci.peer_conn_id && from_conn_id && ci.state != ConnState::Established)
        LearnPeerId(ci, from_conn_id);
    ci.peer_activated = true;
}

SignalingHandshake MakeHandshakeLocked(const ConnectionInfo& ci, HandshakeKind kind) {
    SignalingHandshake pkt{};
    pkt.kind = static_cast<u8>(kind);
    pkt.from_conn_id = static_cast<u32>(ci.conn_id);
    // A delayed offer from the preceding summon must not pin its replacement.
    // Leave the recipient zero while our outgoing peer ID is still provisional.
    if (ci.incoming_id_bound || ci.peer_knows_id ||
        (ci.state == ConnState::Established && ci.peer_conn_id))
        pkt.to_conn_id = ci.peer_conn_id;
    const auto ctx_it = g_contexts.find(ci.ctx_id);
    if (ctx_it != g_contexts.end()) {
        std::memcpy(pkt.online_id_from, ctx_it->second.owner_online_id.data,
                    ORBIS_NP_ONLINEID_MAX_LENGTH);
    }
    std::memcpy(pkt.online_id_to, ci.online_id.data, ORBIS_NP_ONLINEID_MAX_LENGTH);
    auto* netinfo = Common::Singleton<NetUtil::NetUtilInternal>::Instance();
    pkt.mapped_addr = netinfo->GetExternalIp();
    pkt.mapped_port = 0;
    return pkt;
}

void SendHandshakeLocked(ConnectionInfo& ci, SignalingHandshake pkt) {
    if (ci.addr == 0 || ci.port == 0) {
        return;
    }
    if (pkt.kind == static_cast<u8>(HandshakeKind::Check) && Friends::Enabled()) {
        // Retransmit the same pending check until confirmation or the connect
        // deadline. Rotating every 500 ms would reject delayed replies forever.
        // Established keepalives always start a new check.
        ci.check_retried = ci.state != ConnState::Established && ci.check_nonce != 0;
        if (ci.check_retried)
            pkt.nonce = ci.check_nonce;
        else
            ci.check_nonce = pkt.nonce;
    }
    ci.last_handshake_send_us = NowUs();
    const int sent = Stubs::SignalingSendTo(&pkt, sizeof(pkt), ci.addr, ci.port);
    LOG_DEBUG(Lib_NpSignaling, "Handshake[{}] SEND kind={} -> {:#x}:{} ({} bytes, rc={})",
              ci.conn_id, pkt.kind, ci.addr, sceNetNtohs(ci.port), sizeof(pkt), sent);
}

} // namespace

static void StartHandshakeInitiatorLocked(ConnectionInfo& ci) {
    ci.is_initiator = true;
    SetConnStateLocked(ci, ConnState::SendingOffer);
    if (!ci.timeout_callout_armed) {
        ArmTimeoutCalloutLocked(ci, kHandshakeConnectTimeoutMs * 1000);
    }
    ArmStepCalloutLocked(ci, kHandshakeRetransmitMs * 1000);
    SendHandshakeLocked(ci, MakeHandshakeLocked(ci, HandshakeKind::Offer));
}

void QueueActivationLocked(OrbisNpSignalingConnectionId conn_id, std::string_view peer_online_id,
                           bool start_handshake) {
    std::lock_guard lock(g_dispatch_mutex);
    if (!g_dispatch_stop)
        g_pending_activations.push_back({conn_id, std::string(peer_online_id), start_handshake});
}

bool TryStopDispatch() {
    // Close admission before joining any workers. A running callback may
    // itself need a guest lock held by the thread requesting shutdown.
    std::lock_guard lock(g_dispatch_mutex);
    if (callback_context)
        return false;
    g_dispatch_stop = true;
    return true;
}

s32 DeleteSignalingContext(OrbisNpSignalingContextId ctx_id) {
    SignalingMutexGuard lock;
    if (!g_initialized)
        return ORBIS_NP_SIGNALING_ERROR_NOT_INITIALIZED;

    {
        std::lock_guard queue_lock(g_dispatch_mutex);
        // A different thread may free the callback argument on success.
        if (callback_context && callback_context == ctx_id &&
            callback_thread != std::this_thread::get_id()) {
            return ORBIS_NP_SIGNALING_ERROR_CONN_IN_PROGRESS;
        }
        std::erase_if(g_dispatch_queue, [ctx_id](const auto& item) { return item.ctx_id == ctx_id; });
    }

    // No new events can be staged under the signaling lock. Unlink timers
    // and connections directly instead of queuing DEAD to a deleted context.
    for (auto it = g_connections.begin(); it != g_connections.end();) {
        const auto current = it++;
        if (current->second.ctx_id == ctx_id)
            RemoveConnectionLocked(current->first);
    }
    std::erase_if(g_peer_netinfo_results, [ctx_id](const auto& item) {
        return item.second.ctx_id == ctx_id;
    });
    g_contexts.erase(ctx_id);
    return ORBIS_OK;
}

// Both queues share this predicate. A notification alone used to leave
// an idle worker asleep for up to a second when only a summon was ready.
bool DispatchNext() {
    std::unique_lock lock(g_dispatch_mutex);
    g_dispatch_cv.wait(lock, [] {
        return g_dispatch_stop || !g_dispatch_queue.empty() || !g_pending_activations.empty();
    });
    if (g_dispatch_stop)
        return false;
    if (g_dispatch_queue.empty())
        return true; // Process the newly queued activation.
    // All game callbacks are immediate. Only the separate callouts use deadlines.
    const auto dispatch = g_dispatch_queue.front();
    g_dispatch_queue.pop_front();
    if (!dispatch.callback)
        return true;
    callback_context = dispatch.ctx_id;
    callback_thread = std::this_thread::get_id();
    lock.unlock();
    SCOPE_EXIT {
        std::lock_guard queue_lock(g_dispatch_mutex);
        callback_context = 0;
    };
    LOG_INFO(Lib_NpSignaling, "t={} ctxId={} connId={} event={}({})", NowMs(),
             dispatch.ctx_id, dispatch.conn_id, dispatch.event_type,
             SignalingEventName(dispatch.event_type));
    LOG_DEBUG(Lib_NpSignaling,
              "INVOKE signaling_cb={} ctxId={} connId={} event={}({}) errorCode={} arg={}",
              fmt::ptr(reinterpret_cast<void*>(dispatch.callback)), dispatch.ctx_id,
              dispatch.conn_id, dispatch.event_type,
              SignalingEventName(dispatch.event_type), dispatch.error_code,
              fmt::ptr(dispatch.callback_arg));
    dispatch.callback(static_cast<u32>(dispatch.ctx_id), static_cast<u32>(dispatch.conn_id),
                      dispatch.event_type, dispatch.error_code, dispatch.callback_arg);
    return true;
}

void ProcessPendingActivations(std::stop_token stop) {
    std::vector<PendingActivation> work;
    {
        std::lock_guard lock(g_dispatch_mutex);
        if (g_pending_activations.empty()) {
            return;
        }
        work.swap(g_pending_activations);
    }

    for (const PendingActivation& act : work) {
        const auto current = [&](const ConnectionInfo& ci) {
            return ci.state != ConnState::Inactive && ci.locally_activated &&
                   OnlineIdEqualsString(ci.online_id, act.peer_online_id);
        };
        const auto has_route = [](const ConnectionInfo& ci) {
            return ci.addr && ci.port && (ci.peer_activated || ci.state == ConnState::Established);
        };
        bool lookup;
        {
            SignalingMutexGuard lock;
            // Don't start another potentially slow lookup during shutdown.
            if (!g_initialized)
                return;
            const auto it = g_connections.find(act.conn_id);
            if (it == g_connections.end() || !current(it->second)) {
                continue;
            }
            lookup = !has_route(it->second);
        }

        // Resolution may block while the other side completes its own handshake.
        u32 peer_addr = 0;
        u16 peer_port = 0;
        const bool resolved =
            lookup && Stubs::ResolvePeer(act.peer_online_id, &peer_addr, &peer_port, stop) &&
            peer_addr && peer_port;
        bool established;
        {
            SignalingMutexGuard lock;
            if (!g_initialized)
                return;
            const auto it = g_connections.find(act.conn_id);
            if (it == g_connections.end() || !current(it->second)) {
                continue;
            }
            auto& ci = it->second;
            if (!has_route(ci)) {
                if (!resolved) {
                    CoopLink("no address known for '{}'", act.peer_online_id);
                    continue;
                }
                ci.addr = peer_addr;
                ci.port = peer_port;
            }
            SendActivationRequestLocked(ci);
            established = ci.state == ConnState::Established;
            CoopLink("we start sending to '{}' at {}", act.peer_online_id, CoopAddr(ci.addr, ci.port));
            // Never rewind an incoming accept/check or an already established connection.
            if (act.start_handshake && ci.state == ConnState::SendingOffer && !ci.step_callout_armed) {
                StartHandshakeInitiatorLocked(ci);
            }
        }
        if (established) {
            EstablishConnection(act.conn_id, false);
        }
    }
}

// Answer a retry without advancing the state or changing the selected address.
// This also lets a restarted client prove a reused ID on our current route.
static void AnswerRetryLocked(ConnectionInfo& peer, HandshakeKind kind) {
    const auto response = kind == HandshakeKind::Offer ? HandshakeKind::Accept
                                                       : HandshakeKind::Check;
    auto probe = MakeHandshakeLocked(peer, response);
    if (response == HandshakeKind::Check)
        probe.nonce = static_cast<u64>(NowUs());
    SendHandshakeLocked(peer, probe);
}

void HandleHandshakePacket(u32 from_addr, u16 from_port, const SignalingHandshake& pkt) {
    char from_id_buf[ORBIS_NP_ONLINEID_MAX_LENGTH + 1]{};
    std::memcpy(from_id_buf, pkt.online_id_from, ORBIS_NP_ONLINEID_MAX_LENGTH);
    const std::string from_id(from_id_buf);
    const HandshakeKind kind = static_cast<HandshakeKind>(pkt.kind);
    const bool friends = Friends::Enabled();
    if (friends && (from_id.empty() || kind < HandshakeKind::Offer || kind > HandshakeKind::ConnectBack))
        return;

    if (kind == HandshakeKind::ConnectBack) {
        if (!friends || !pkt.nonce)
            return;
        SignalingMutexGuard lock;
        bool matched = false;
        for (auto& [cid, ci] : g_connections) {
            if (!ci.locally_activated || !ci.is_initiator || ci.state != ConnState::SendingOffer ||
                ci.peer_activated || ci.last_peer_rx_us || ci.addr != from_addr ||
                !OnlineIdEqualsString(ci.online_id, from_id))
                continue;
            const auto ctx = g_contexts.find(ci.ctx_id);
            if (ctx == g_contexts.end() || !ctx->second.active ||
                std::memcmp(ctx->second.owner_online_id.data, pkt.online_id_to,
                            ORBIS_NP_ONLINEID_MAX_LENGTH) ||
                !Friends::TakeReturnPath(from_id, from_addr, from_port, cid, pkt.nonce))
                continue;
            // Reply while the reverse opening is fresh. This is not a handshake
            // acknowledgement: keep the original retry and timeout callouts.
            matched = true;
            ci.port = from_port;
            SendActivationRequestLocked(ci);
            SendHandshakeLocked(ci, MakeHandshakeLocked(ci, HandshakeKind::Offer));
            CoopLink("answering '{}' on the return path", from_id);
            break;
        }
        if (!matched)
            Net::Trace::Note("connect back unmatched");
        return;
    }

    s32 establish_conn = 0;
    SignalingHandshake reply{};
    bool send_reply = false;
    s32 reply_conn = 0;

    {
        SignalingMutexGuard lock;

        s32 conn_id = 0;
        for (auto& [cid, ci] : g_connections) {
            if (ci.state == ConnState::Inactive ||
                (friends && pkt.to_conn_id && pkt.to_conn_id != cid)) {
                continue;
            }
            if (OnlineIdEqualsString(ci.online_id, from_id) &&
                (!friends || AcceptSourceLocked(ci, from_id, pkt.online_id_to, from_addr, from_port))) {
                conn_id = cid;
                break;
            }
        }

        if (conn_id != 0) {
            auto& peer = g_connections[conn_id];
            // The Offer and Check can arrive alongside a replacement request
            // we declined. Never confirm them on the previous incoming link.
            // Outgoing attempts can still correct a tentative ACK by challenge.
            if (friends && (peer.state == ConnState::Established || peer.incoming_id_bound) &&
                pkt.from_conn_id != peer.peer_conn_id)
                return;
            if (friends && (kind == HandshakeKind::Offer || kind == HandshakeKind::Accept)) {
                const bool same_id = pkt.from_conn_id == peer.peer_conn_id;
                if (peer.state == ConnState::Established) {
                    // Older clients may still be one step behind after a lost reply.
                    const bool finished = peer.peer_established &&
                                          peer.established_sender == peer.peer_conn_id;
                    if (!peer.deactivate_lingering && !finished)
                        AnswerRetryLocked(peer, kind);
                    return;
                }
                if (!same_id && pkt.from_conn_id && RecentlyRetiredLocked(peer, pkt.from_conn_id)) {
                    if (!peer.peer_activated && peer.addr == from_addr && peer.port == from_port)
                        AnswerRetryLocked(peer, kind);
                    return;
                }
            }
            if (friends && kind == HandshakeKind::CheckAck) {
                if (!pkt.nonce || pkt.nonce != peer.check_nonce ||
                    peer.addr != from_addr || peer.port != from_port)
                    return;
                peer.check_nonce = 0;
                if (peer.state != ConnState::Established)
                    LearnPeerId(peer, pkt.from_conn_id);
            }
            if (friends && kind == HandshakeKind::Check && !peer.peer_activated &&
                peer.state != ConnState::Established) {
                return;
            }
            peer.last_peer_rx_us = NowUs();
        }

        if (kind == HandshakeKind::Offer) {
            if (conn_id == 0) {
                if (friends) {
                    ++Net::Direct::no_link;
                    Net::Trace::Note("offer without matching link");
                }
                return;
            }
            ConnectionInfo& ci = g_connections[conn_id];
            ci.addr = from_addr;
            ci.port = from_port;
            NotePeerActivationLocked(ci, friends, pkt.from_conn_id);
            if (!friends && pkt.mapped_addr != 0) {
                ci.addr = pkt.mapped_addr;
            }
            if (ci.state != ConnState::Established) {
                // Reply to a crossed offer, but never rewind our own check.
                const bool checking = friends && ci.state == ConnState::ConnCheck;
                if (!checking)
                    SetConnStateLocked(ci, ConnState::SendingAccept);
                if (!ci.timeout_callout_armed) {
                    ArmTimeoutCalloutLocked(ci, kHandshakeConnectTimeoutMs * 1000);
                }
                if (!checking || !ci.step_callout_armed)
                    ArmStepCalloutLocked(ci, kHandshakeRetransmitMs * 1000);
                reply = MakeHandshakeLocked(ci, HandshakeKind::Accept);
                send_reply = true;
                reply_conn = conn_id;
            }
        } else if (conn_id == 0) {
            return;
        } else if (kind == HandshakeKind::Accept) {
            ConnectionInfo& ci = g_connections[conn_id];
            NotePeerActivationLocked(ci, friends, pkt.from_conn_id);
            if (!friends && pkt.mapped_addr != 0) {
                ci.addr = pkt.mapped_addr;
                if (ci.state != ConnState::Established && ci.addr == from_addr && from_port) {
                    ci.port = from_port;
                }
            } else {
                ci.addr = from_addr;
                ci.port = from_port;
            }
            if (ci.state == ConnState::SendingOffer || ci.state == ConnState::WaitAccept ||
                ci.state == ConnState::SendingAccept || ci.state == ConnState::WaitOffer) {
                SetConnStateLocked(ci, ConnState::ConnCheck);
                ArmStepCalloutLocked(ci, kHandshakeRetransmitMs * 1000);
                reply = MakeHandshakeLocked(ci, HandshakeKind::Check);
                reply.nonce = static_cast<u64>(NowUs());
                send_reply = true;
                reply_conn = conn_id;
            }
        } else if (kind == HandshakeKind::Check) {
            ConnectionInfo& ci = g_connections[conn_id];
            reply = MakeHandshakeLocked(ci, HandshakeKind::CheckAck);
            reply.nonce = pkt.nonce;
            send_reply = true;
            reply_conn = conn_id;
            // Once the partner gets this ACK it may finish and stop answering
            // offers. Our next retry must be a check even if its Accept was lost.
            const bool waiting = ci.state == ConnState::SendingOffer || ci.state == ConnState::WaitAccept;
            if (ci.state == ConnState::SendingAccept || ci.state == ConnState::WaitOffer ||
                (friends && waiting)) {
                SetConnStateLocked(ci, ConnState::ConnCheck);
                // A peer can reach us before ProcessPendingActivations has
                // armed the first step. Don't leave the check unscheduled.
                if (friends && !ci.step_callout_armed)
                    ArmStepCalloutLocked(ci, kHandshakeRetransmitMs * 1000);
            }
        } else if (kind == HandshakeKind::CheckAck) {
            ConnectionInfo& ci = g_connections[conn_id];
            const u64 rtt_us = static_cast<u64>(NowUs()) - pkt.nonce;
            // After a retransmission we cannot tell which copy was answered.
            if (!ci.check_retried && rtt_us <= INT32_MAX) {
                RecordRttSampleLocked(conn_id, static_cast<s32>(rtt_us));
            }
            if (ci.state != ConnState::Established) {
                establish_conn = conn_id;
            }
        }
    }

    if (send_reply) {
        SignalingMutexGuard lock;
        const auto it = g_connections.find(reply_conn);
        if (it != g_connections.end()) {
            SendHandshakeLocked(it->second, reply);
        }
    }

    if (establish_conn != 0) {
        EstablishConnection(establish_conn, true);
    }
}

static void PS4_SYSV_ABI TimeoutCalloutHandler(u64 arg) {
    const s32 conn_id = static_cast<s32>(arg & 0xffffffffu);
    SignalingMutexGuard lock;
    const auto it = g_connections.find(conn_id);
    if (it == g_connections.end())
        return;
    ConnectionInfo& ci = it->second;
    if (!g_initialized || !ci.timeout_callout_armed || ci.timeout_callout.arg != arg)
        return;
    ci.timeout_callout_armed = false;
    // Don't let a reactivation slip between validating and consuming the timeout.
    if (ci.state != ConnState::Established || ci.deactivate_lingering)
        CloseConnectionAndDispatchDead(conn_id, ORBIS_NP_SIGNALING_ERROR_TIMEOUT);
}

static void PS4_SYSV_ABI StepCalloutHandler(u64 arg) {
    const s32 conn_id = static_cast<s32>(arg & 0xffffffffu);
    {
        SignalingMutexGuard lock;
        const auto it = g_connections.find(conn_id);
        if (it == g_connections.end()) {
            return;
        }
        ConnectionInfo& ci = it->second;
        if (!g_initialized || !ci.step_callout_armed || ci.step_callout.arg != arg)
            return;
        ci.step_callout_armed = false;
        const s64 now_us = NowUs();

        if (ci.state == ConnState::Established) {
            if (!ci.deactivate_lingering && ci.addr != 0 && ci.port != 0) {
                if (!ci.resume_check && ci.last_peer_rx_us != 0 &&
                    now_us - ci.last_peer_rx_us >= kEstablishedLivenessTimeoutMs * 1000) {
                    // Keep the timeout decision and removal together. A reply
                    // that won the lock first has already refreshed this peer.
                    CloseConnectionAndDispatchDead(conn_id, ORBIS_NP_SIGNALING_ERROR_TIMEOUT);
                    return;
                } else if (ci.repeat_established) {
                    ci.repeat_established = false;
                    const auto notice = MakeControlLocked(ci, ControlKind::Established);
                    Stubs::ControlSendTo(&notice, sizeof(notice), ci.addr, ci.port);
                    ArmStepCalloutLocked(ci, (kKeepaliveIntervalMs - kHandshakeRetransmitMs) * 1000);
                } else {
                    ci.resume_check = false;
                    SignalingHandshake pkt = MakeHandshakeLocked(ci, HandshakeKind::Check);
                    pkt.nonce = static_cast<u64>(now_us);
                    SendHandshakeLocked(ci, pkt);
                    ArmStepCalloutLocked(ci, kKeepaliveIntervalMs * 1000);
                }
            }
        } else if (ci.state != ConnState::Inactive) {
            if (ci.addr != 0 && ci.port != 0) {
                // An unaddressed legacy Offer may be from the preceding summon.
                // Keep retrying activation on this route until the attempt is
                // acknowledged. Never rotate a route that already answered.
                const bool tentative = Friends::Enabled() && !ci.peer_knows_id && !ci.incoming_id_bound;
                const bool retry_activation =
                    ci.is_initiator && ci.locally_activated && (!ci.peer_activated || tentative);
                if (retry_activation && !ci.peer_activated && !ci.last_peer_rx_us) {
                    const auto name = OnlineIdToString(ci.online_id);
                    u32 addr = ci.addr;
                    unsigned attempt = ci.route_attempt + 1u;
                    Net::Trace::Note("activation retry", static_cast<int>(attempt));
                    const u16 port = Friends::RetryPort(name, addr, ci.port, attempt, ci.conn_id);
                    ci.route_attempt = static_cast<u8>(attempt);
                    if (port && (port != ci.port || addr != ci.addr)) {
                        Net::Trace::Note(addr != ci.addr ? "retry address changed" : "retry port changed");
                        ci.addr = addr;
                        ci.port = port;
                        if (!ci.route_change_logged) {
                            ci.route_change_logged = true;
                            CoopLink("trying an alternate UDP endpoint for '{}'", name);
                        }
                    }
                }
                HandshakeKind kind = HandshakeKind::Offer;
                switch (ci.state) {
                case ConnState::SendingOffer:
                case ConnState::WaitAccept:
                    kind = HandshakeKind::Offer;
                    break;
                case ConnState::SendingAccept:
                case ConnState::WaitOffer:
                    kind = HandshakeKind::Accept;
                    break;
                case ConnState::ConnCheck:
                    kind = HandshakeKind::Check;
                    break;
                default:
                    break;
                }
                SignalingHandshake pkt = MakeHandshakeLocked(ci, kind);
                if (kind == HandshakeKind::Check) {
                    pkt.nonce = static_cast<u64>(now_us);
                }
                SendHandshakeLocked(ci, pkt);
                if (retry_activation) {
                    SendActivationRequestLocked(ci);
                }
            }
            ArmStepCalloutLocked(ci, kHandshakeRetransmitMs * 1000);
        }
    }
}

static SignalingControl MakeControlLocked(const ConnectionInfo& ci, ControlKind kind) {
    SignalingControl pkt{};
    pkt.kind = static_cast<u8>(kind);
    pkt.from_conn_id = static_cast<u32>(ci.conn_id);
    const auto ctx_it = g_contexts.find(ci.ctx_id);
    if (ctx_it != g_contexts.end()) {
        std::memcpy(pkt.online_id_from, ctx_it->second.owner_online_id.data,
                    ORBIS_NP_ONLINEID_MAX_LENGTH);
    }
    std::memcpy(pkt.online_id_to, ci.online_id.data, ORBIS_NP_ONLINEID_MAX_LENGTH);
    auto* netinfo = Common::Singleton<NetUtil::NetUtilInternal>::Instance();
    pkt.mapped_addr = netinfo->GetExternalIp();
    if (kind != ControlKind::ActivationRequest && Friends::Enabled() && ci.peer_conn_id <= 0x7fff)
        pkt.mapped_port = ci.peer_conn_id ? static_cast<u16>(ci.peer_conn_id)
                                          : ci.provisional_recipient;
    return pkt;
}

void SendActivationRequestLocked(const ConnectionInfo& ci) {
    if (ci.addr == 0 || ci.port == 0) {
        return;
    }
    SignalingControl pkt = MakeControlLocked(ci, ControlKind::ActivationRequest);
    Stubs::ControlSendTo(&pkt, sizeof(pkt), ci.addr, ci.port);
}

void SendControlCloseLocked(const ConnectionInfo& ci, ControlReason reason) {
    if (ci.addr == 0 || ci.port == 0) {
        LOG_WARNING(Lib_NpSignaling,
                    "Control Close SEND skipped: connId={} reason={} unresolved endpoint",
                    ci.conn_id, static_cast<u16>(reason));
        return;
    }
    SignalingControl pkt = MakeControlLocked(ci, ControlKind::Close);
    pkt.reason = static_cast<u16>(reason);
    const int rc = Stubs::ControlSendTo(&pkt, sizeof(pkt), ci.addr, ci.port);
    LOG_INFO(Lib_NpSignaling, "Control Close SEND: connId={} reason={} dst={:#x}:{} rc={}",
             ci.conn_id, static_cast<u16>(reason), ci.addr, sceNetNtohs(ci.port), rc);
}

void HandleControlPacket(u32 from_addr, u16 from_port, const SignalingControl& pkt) {
    char from_id_buf[ORBIS_NP_ONLINEID_MAX_LENGTH + 1]{};
    std::memcpy(from_id_buf, pkt.online_id_from, ORBIS_NP_ONLINEID_MAX_LENGTH);
    const std::string from_id(from_id_buf);
    const ControlKind kind = static_cast<ControlKind>(pkt.kind);
    const bool friends = Friends::Enabled();
    if (friends && (from_id.empty() || kind < ControlKind::ActivationRequest ||
                    kind > ControlKind::Established)) {
        return;
    }

    s32 establish_conn = 0;
    s32 dead_conn = 0;
    s32 peer_deactivated_conn = 0;
    s32 retired_conn = 0;
    {
        SignalingMutexGuard lock;

        s32 conn_id = 0;
        s32 lingering = 0;
        // Friends use the otherwise unused port field to address one local attempt.
        const bool addressed = friends && kind != ControlKind::ActivationRequest && pkt.mapped_port;
        for (auto& [cid, ci] : g_connections) {
            if (ci.state == ConnState::Inactive ||
                (addressed && pkt.mapped_port != cid)) {
                continue;
            }
            if (OnlineIdEqualsString(ci.online_id, from_id)) {
                // Co-op with friends (12-15): a new request from the peer replaces a connection we
                // deactivated and left lingering (see sceNpSignalingActivateConnection), so our
                // game sees it exactly as a first request instead of nothing.
                if (friends && kind == ControlKind::ActivationRequest &&
                    ci.state == ConnState::Established && ci.deactivate_lingering &&
                    !ci.locally_activated) {
                    lingering = cid;
                    continue;
                }
                // A rejected activation must never fall through and allocate a duplicate.
                if (friends &&
                    !AcceptSourceLocked(ci, from_id, pkt.online_id_to, from_addr, from_port)) {
                    return;
                }
                conn_id = cid;
                break;
            }
        }

        if (kind == ControlKind::ActivationRequest) {
            if (conn_id == 0) {
                s32 ctx_id = 0;
                char to_id_buf[ORBIS_NP_ONLINEID_MAX_LENGTH + 1]{};
                std::memcpy(to_id_buf, pkt.online_id_to, ORBIS_NP_ONLINEID_MAX_LENGTH);
                const std::string to_id(to_id_buf);
                for (auto& [cid, ctx] : g_contexts) {
                    if (ctx.active && OnlineIdEqualsString(ctx.owner_online_id, to_id)) {
                        ctx_id = cid;
                        break;
                    }
                }
                if (ctx_id == 0) {
                    if (friends) {
                        ++Net::Direct::no_owner;
                        Net::Trace::Note("activation without active owner");
                    }
                    return;
                }
                if (friends && !Friends::KnownSignalSource(from_id, from_addr, from_port)) {
                    return;
                }
                conn_id = AllocateConnectionIdLocked();
                if (conn_id < 0) {
                    return;
                }
                retired_conn = lingering;
                ConnectionInfo ci{};
                ci.conn_id = conn_id;
                ci.ctx_id = ctx_id;
                ci.locally_activated = false;
                SetNpOnlineId(ci.online_id,
                              std::string_view(reinterpret_cast<const char*>(pkt.online_id_from),
                                               ORBIS_NP_ONLINEID_MAX_LENGTH));
                ci.npid.handle = ci.online_id;
                g_connections[conn_id] = std::move(ci);
                g_npid_to_conn[MakeCtxNpIdKey(ctx_id, g_connections[conn_id].npid)] = conn_id;
                Net::Trace::Note("incoming link created");
                CoopLink("'{}' reached us first, from {}", from_id, CoopAddr(from_addr, from_port));
                LOG_INFO(Lib_NpSignaling,
                         "Control: ActivationRequest from '{}' -> created answerer connection {}",
                         from_id, conn_id);
            }
            ConnectionInfo& ci = g_connections[conn_id];
            // Let the new sender keep retrying until the old link is released.
            if (friends && (ci.peer_conn_id || ci.state == ConnState::Established) &&
                ci.peer_conn_id != pkt.from_conn_id)
                return;
            // A lingering predecessor is retired only after unlocking. Don't
            // let its retransmitted request claim a replacement in the meantime.
            const bool provisional = friends && pkt.from_conn_id &&
                pkt.from_conn_id != ci.peer_conn_id &&
                ((retired_conn && g_connections.at(retired_conn).peer_conn_id == pkt.from_conn_id) ||
                 RecentlyRetiredLocked(ci, pkt.from_conn_id));
            if (provisional) {
                if (ci.state != ConnState::Inactive)
                    return;
                if (pkt.from_conn_id <= 0x7fff)
                    ci.provisional_recipient = static_cast<u16>(pkt.from_conn_id);
            } else {
                NotePeerActivationLocked(ci, friends, pkt.from_conn_id);
                if (friends && pkt.from_conn_id)
                    ci.incoming_id_bound = true;
            }
            ci.addr = (!friends && pkt.mapped_addr != 0) ? pkt.mapped_addr : from_addr;
            ci.port = from_port;
            // Acknowledge before the offer, on the same socket as activation.
            if (ci.addr && ci.port) {
                const auto ack = MakeControlLocked(ci, ControlKind::ActivationAck);
                Stubs::ControlSendTo(&ack, sizeof(ack), ci.addr, ci.port);
            }
            if (ci.state == ConnState::Inactive) {
                StartHandshakeInitiatorLocked(ci);
            }
        } else if (conn_id == 0) {
            LOG_INFO(Lib_NpSignaling,
                     "Control RECV ignored: kind={} from='{}' src={:#x}:{} no matching connection",
                     pkt.kind, from_id, from_addr, sceNetNtohs(from_port));
            return;
        } else if (kind == ControlKind::ActivationAck) {
            ConnectionInfo& ci = g_connections[conn_id];
            if (!ci.peer_activated && ci.state != ConnState::Established &&
                (friends || ci.addr == from_addr) && from_port) {
                // An old ACK must not pin a new attempt to the previous port.
                // A reused ID can still connect via Offer/Accept and CheckAck.
                if (friends && !addressed && pkt.from_conn_id &&
                    RecentlyRetiredLocked(ci, pkt.from_conn_id))
                    return;
                if (friends)
                    LearnPeerId(ci, pkt.from_conn_id);
                ci.addr = from_addr;
                // A reply to the preceding retry can arrive after we switched ports.
                ci.port = from_port;
            }
            if (addressed && ci.peer_conn_id == pkt.from_conn_id)
                ci.peer_knows_id = true;
            ci.peer_activated = true;
            if (!friends && pkt.mapped_addr != 0) {
                ci.addr = pkt.mapped_addr;
            }
        } else if (kind == ControlKind::Established) {
            ConnectionInfo& ci = g_connections[conn_id];
            if (friends) {
                // Either side can finish first. Save an early notification,
                // but only deliver it once its sender matches the proven ID.
                if (ci.state == ConnState::Established && ci.peer_conn_id != pkt.from_conn_id)
                    return;
                if (ci.peer_established && ci.established_sender != pkt.from_conn_id &&
                    !addressed && RecentlyRetiredLocked(ci, pkt.from_conn_id))
                    return;
                if (ci.established_addressed && !addressed &&
                    ci.established_sender != pkt.from_conn_id)
                    return;
                if (ci.established_sender != pkt.from_conn_id)
                    ci.established_addressed = false;
                ci.established_addressed |= addressed;
                ci.established_sender = pkt.from_conn_id;
                if (addressed && ci.peer_conn_id == pkt.from_conn_id)
                    ci.peer_knows_id = true;
            }
            ci.peer_established = true;
            if (ci.state == ConnState::Established) {
                establish_conn = conn_id;
            }
        } else if (kind == ControlKind::Close) {
            ConnectionInfo& ci = g_connections[conn_id];
            // A peer that acknowledged our ID knows where to address a Close.
            // An earlier, unaddressed cancel can outlive a restart with the same ID.
            if (friends && !addressed && ci.peer_knows_id)
                return;
            // A targeted cancellation may overtake its activation ACK on the
            // current route. A legacy Close still needs the learned sender ID.
            const bool early_cancel = addressed && !ci.peer_conn_id &&
                ci.state != ConnState::Established && ci.addr == from_addr && ci.port == from_port;
            if (friends && pkt.from_conn_id != ci.peer_conn_id && !early_cancel)
                return;
            const ControlReason reason = static_cast<ControlReason>(pkt.reason);
            LOG_INFO(Lib_NpSignaling,
                     "Control Close RECV: connId={} from='{}' reason={} src={:#x}:{} state={}",
                     conn_id, from_id, pkt.reason, from_addr, sceNetNtohs(from_port),
                     static_cast<s32>(ci.state));
            if (reason == ControlReason::Deactivate && ci.state == ConnState::Established) {
                peer_deactivated_conn = conn_id;
            } else {
                dead_conn = conn_id;
            }
        }
    }

    if (retired_conn != 0) {
        LOG_INFO(Lib_NpSignaling, "Control: ActivationRequest from '{}' retires lingering connection {}",
                 from_id, retired_conn);
        CloseConnectionAndDispatchDead(retired_conn, ORBIS_NP_SIGNALING_ERROR_TERMINATED_BY_PEER);
    }
    if (establish_conn != 0) {
        EstablishConnection(establish_conn, false);
    }
    if (peer_deactivated_conn != 0) {
        DispatchConnectionEvent(peer_deactivated_conn, ORBIS_NP_SIGNALING_EVENT_PEER_DEACTIVATED,
                                0);
    }
    if (dead_conn != 0) {
        CloseConnectionAndDispatchDead(dead_conn, ORBIS_NP_SIGNALING_ERROR_TERMINATED_BY_PEER);
    }
}

void SendStunPing(s32 ctx_id) {
    if (!Stubs::Matching2Enabled()) {
        return;
    }

    OrbisNpOnlineId online_id{};

    {
        SignalingMutexGuard lock;
        const auto it = g_contexts.find(ctx_id);
        if (it == g_contexts.end() || !it->second.active) {
            return;
        }
        online_id = it->second.owner_online_id;
    }

    if (!Stubs::EnsureTransport()) {
        return;
    }

    const auto [server_addr, server_udp] = Stubs::MmServerEndpoint();

    if (server_addr == 0 || server_udp == 0) {
        LOG_WARNING(Lib_NpSignaling, "ctxId={} skipped (server_addr={:#x} udp_port={})", ctx_id,
                    server_addr, sceNetNtohs(server_udp));
        return;
    }

    StunPing ping{};
    ping.cmd = 0x01;
    std::memcpy(ping.online_id, online_id.data, ORBIS_NP_ONLINEID_MAX_LENGTH);
    ping.local_ip = Stubs::AdvertisedAddr();

    LOG_DEBUG(Lib_NpSignaling, "ctxId={} online_id='{}' server={:#x}:{} local_ip={:#x}", ctx_id,
              OnlineIdToString(online_id), server_addr, sceNetNtohs(server_udp), ping.local_ip);

    Stubs::SignalingSendTo(&ping, sizeof(ping), server_addr, server_udp);
}

s32 GetActiveConnectionIdForPeer(std::string_view online_id) {
    SignalingMutexGuard lock;
    for (const auto& [conn_id, ci] : g_connections) {
        if (OnlineIdEqualsString(ci.online_id, online_id) &&
            ci.status == ORBIS_NP_SIGNALING_CONN_STATUS_ACTIVE) {
            return conn_id;
        }
    }
    return 0;
}

s32 GetConnectionStatusForPeer(std::string_view online_id, s32* out_conn_id) {
    SignalingMutexGuard lock;
    for (const auto& [conn_id, ci] : g_connections) {
        if (OnlineIdEqualsString(ci.online_id, online_id)) {
            if (out_conn_id) {
                *out_conn_id = conn_id;
            }
            return ci.status;
        }
    }
    if (out_conn_id) {
        *out_conn_id = 0;
    }
    return ORBIS_NP_SIGNALING_CONN_STATUS_INACTIVE;
}

void ClearActiveDeadlines() {}
void SetRoomLeft() {}
void ClearConnectionDeadlineForPeer(std::string_view) {}

bool GetPeerAddress(std::string_view online_id, u32* out_addr, u16* out_port) {
    SignalingMutexGuard lock;
    for (const auto& [conn_id, ci] : g_connections) {
        if (OnlineIdEqualsString(ci.online_id, online_id)) {
            if (out_addr)
                *out_addr = ci.addr;
            if (out_port)
                *out_port = ci.port;
            return true;
        }
    }
    return false;
}

} // namespace Libraries::Np::NpSignaling
