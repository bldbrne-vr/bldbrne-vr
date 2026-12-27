// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later

#include "core/libraries/np/friends/friends_coop.h"
#include "core/vr/coop_walls.h"
#include "core/libraries/np/friends/chalice_catalog.h"
#include "core/libraries/np/friends/community_glyphs.h"
#include "core/libraries/np/friends/friends_discovery.h"
#include "core/libraries/np/friends/rejoin_party.h"
#include "core/libraries/np/friends/peer_probe.h"
#include "core/libraries/np/friends/direct_check.h"
#include "core/libraries/np/friends/friends_mutex.h"
#include "core/libraries/network/coop_trace.h"
#include "core/libraries/network/p2p_receive_stats.h"
#include "core/libraries/network/relay_clock.h"
#ifdef BBVR_UDP_RELAY
#include "core/libraries/network/udp_relay_game.h"
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <iterator>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <random>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <httplib.h>
#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <fmt/ranges.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>

#include "common/logging/log.h"
#include "common/path_util.h"
#include "common/render_diagnostic.h"
#include "common/singleton.h"
#include "core/libraries/network/net_upnp.h"
#include "core/libraries/network/net_util.h"
#include "core/libraries/network/sockets.h"
#include "core/libraries/np/np_types2.h"
#include "core/libraries/np/np_signaling/np_signaling_state.h"
#include "core/vr/vr_ini.h"
#include "shadnet.pb.h"
#include "shadnet/client.h"

// A co-op note: in the log (logging builds) and in log/coop.txt (every build, releases too: the
// user, 2026-12-13, for tests between two PCs).
#define COOP_NOTE(level, ...)                                                                      \
    do {                                                                                           \
        try {                                                                                      \
            const std::string coop_note_ = fmt::format(__VA_ARGS__);                              \
            level(Lib_NpMatching2, "friends: {}", coop_note_);                                     \
            Common::RenderDiagnostic::WriteCoop(coop_note_);                                       \
        } catch (...) {                                                                            \
        }                                                                                          \
    } while (false)

namespace Libraries::Np::Friends {
namespace {

using json = nlohmann::json;
using ordered_json = nlohmann::ordered_json;
using Clock = std::chrono::steady_clock;

s64 UnixMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

std::string Env(const char* name) {
    const char* v = std::getenv(name);
    return v != nullptr ? std::string{v} : std::string{};
}

// vr.ini as the launcher's Online tab writes it (the same file the VR settings come from:
// VR_INI, else the user directory's), read once.
const std::string& IniText() {
    static const std::string text = [] {
        std::filesystem::path path;
        if (const char* o = std::getenv("VR_INI"); o != nullptr && o[0] != '\0') {
            path = o;
        } else {
            path = Common::FS::GetUserPath(Common::FS::PathType::UserDir) / "vr.ini";
        }
        std::string out;
        VR::Ini::ReadText(path, out);
        return out;
    }();
    return text;
}

// A friends setting: the environment variable (test runs) wins over the vr.ini key. The ini's
// keys count only while its friends_coop switch is on (the default since 2026-12-13, the user: "coop
// with friends needs to be ON by default"; nothing goes online without a password), so turning it
// off ("0") keeps the password.
std::string Setting(const char* env, const char* key) {
    if (!VR::Ini::FriendsCoopOn(VR::Ini::ValueOf(IniText(), "friends_coop").value_or("1"))) {
        return {};
    }
    if (std::string v = Env(env); !v.empty()) {
        return v;
    }
    return VR::Ini::ValueOf(IniText(), key).value_or("");
}

u64 Fnv64(std::string_view s) {
    u64 h = 1469598103934665603ull;
    for (const char c : s) {
        h = (h ^ static_cast<u8>(c)) * 1099511628211ull;
    }
    return h;
}

// ---- base64 -------------------------------------------------------------------------------------
constexpr char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string ToB64(const u8* data, size_t size) {
    std::string out;
    out.reserve((size + 2) / 3 * 4);
    for (size_t i = 0; i < size; i += 3) {
        const u32 n = (static_cast<u32>(data[i]) << 16) |
                      (i + 1 < size ? static_cast<u32>(data[i + 1]) << 8 : 0) |
                      (i + 2 < size ? static_cast<u32>(data[i + 2]) : 0);
        out += B64[(n >> 18) & 63];
        out += B64[(n >> 12) & 63];
        out += i + 1 < size ? B64[(n >> 6) & 63] : '=';
        out += i + 2 < size ? B64[n & 63] : '=';
    }
    return out;
}

bool FromB64(std::string_view in, std::vector<u8>& out) {
    out.clear();
    u32 acc = 0;
    int bits = 0;
    for (const char c : in) {
        if (c == '=' || c == '\n' || c == '\r') {
            continue;
        }
        const char* p = std::strchr(B64, c);
        if (p == nullptr || c == '\0') {
            return false;
        }
        acc = (acc << 6) | static_cast<u32>(p - B64);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<u8>(acc >> bits));
        }
    }
    return true;
}

std::string Hex(const u8* data, size_t size) {
    static constexpr char H[] = "0123456789abcdef";
    std::string s;
    for (size_t i = 0; i < size; ++i) {
        s += H[data[i] >> 4];
        s += H[data[i] & 15];
    }
    return s;
}

// ---- the room key -------------------------------------------------------------------------------
struct Keys {
    std::string topic;          // what the relays see
    std::array<u8, 32> key{};   // never leaves this PC
};

// Friends read passwords to each other: capitals and extra spaces do not matter ("Moon  Presence"
// and "moon presence" are one room).
std::string Normalized(std::string_view typed) {
    std::string out;
    for (const char c : typed) {
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            if (!out.empty() && out.back() != ' ') {
                out += ' ';
            }
        } else {
            out += (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
        }
    }
    while (!out.empty() && out.back() == ' ') {
        out.pop_back();
    }
    return out;
}

Keys DeriveKeys(const std::string& typed) {
    static constexpr char Salt[] = "bldbrne-vr friends co-op v1";
    const std::string password = Normalized(typed);
    std::array<u8, 32> master{};
    PKCS5_PBKDF2_HMAC(password.data(), static_cast<int>(password.size()),
                      reinterpret_cast<const u8*>(Salt), sizeof(Salt) - 1, 150000, EVP_sha256(),
                      static_cast<int>(master.size()), master.data());
    Keys k{};
    std::array<u8, 32> room{};
    unsigned len = 0;
    HMAC(EVP_sha256(), master.data(), static_cast<int>(master.size()),
         reinterpret_cast<const u8*>("room"), 4, room.data(), &len);
    HMAC(EVP_sha256(), master.data(), static_cast<int>(master.size()),
         reinterpret_cast<const u8*>("key"), 3, k.key.data(), &len);
    k.topic = "bbvr" + Hex(room.data(), 16);
    return k;
}

// ChaCha20-Poly1305: base64(nonce 12 | sealed). The topic is bound in as associated data.
std::string Seal(const Keys& k, const std::string& plain) {
    std::array<u8, 12> nonce{};
    RAND_bytes(nonce.data(), static_cast<int>(nonce.size()));
    EVP_AEAD_CTX* ctx = EVP_AEAD_CTX_new();
    if (ctx == nullptr || EVP_AEAD_CTX_init(ctx, EVP_aead_chacha20_poly1305(), k.key.data(), k.key.size(),
                                            EVP_AEAD_DEFAULT_TAG_LENGTH, nullptr) != 1) {
        EVP_AEAD_CTX_free(ctx);
        return {};
    }
    std::vector<u8> out(nonce.size() + plain.size() + EVP_AEAD_max_overhead(EVP_aead_chacha20_poly1305()));
    std::memcpy(out.data(), nonce.data(), nonce.size());
    size_t sealed = 0;
    const bool ok = EVP_AEAD_CTX_seal(ctx, out.data() + nonce.size(), &sealed, out.size() - nonce.size(),
                                      nonce.data(), nonce.size(),
                                      reinterpret_cast<const u8*>(plain.data()), plain.size(),
                                      reinterpret_cast<const u8*>(k.topic.data()), k.topic.size()) == 1;
    EVP_AEAD_CTX_free(ctx);
    return ok ? ToB64(out.data(), nonce.size() + sealed) : std::string{};
}

bool Open(const Keys& k, std::string_view text, std::string& plain) {
    std::vector<u8> raw;
    if (!FromB64(text, raw) || raw.size() < 12 + 16) {
        return false;
    }
    EVP_AEAD_CTX* ctx = EVP_AEAD_CTX_new();
    if (ctx == nullptr || EVP_AEAD_CTX_init(ctx, EVP_aead_chacha20_poly1305(), k.key.data(), k.key.size(),
                                            EVP_AEAD_DEFAULT_TAG_LENGTH, nullptr) != 1) {
        EVP_AEAD_CTX_free(ctx);
        return false;
    }
    std::vector<u8> out(raw.size());
    size_t opened = 0;
    const bool ok = EVP_AEAD_CTX_open(ctx, out.data(), &opened, out.size(), raw.data(), 12,
                                      raw.data() + 12, raw.size() - 12,
                                      reinterpret_cast<const u8*>(k.topic.data()), k.topic.size()) == 1;
    EVP_AEAD_CTX_free(ctx);
    if (ok) {
        plain.assign(reinterpret_cast<const char*>(out.data()), opened);
    }
    return ok;
}

// The room key in use: from the password at the start, and again when the in-game VR page gives
// a new one (Rekey: the relays move to the new room while the game runs).
std::mutex g_keys_mutex;
Keys g_keys_now;
std::atomic<u32> g_keys_gen{0};
std::atomic<u32> g_logout_count{};
Keys KeysNow(u32* generation = nullptr) {
    std::lock_guard lock(g_keys_mutex);
    if (generation) {
        *generation = g_keys_gen.load(std::memory_order_relaxed);
    }
    return g_keys_now;
}

// ---- state --------------------------------------------------------------------------------------
// All snapshots are taken under g.mutex. Pre-claim traffic has no reliable
// peer identity yet, so keep it separate from per-peer post-claim totals.
struct ProbeCounts {
    u64 unknown{}, ineligible{}, stale{}, auth{}, verified{};
    void Record(Probe::Result result) {
        switch (result) {
        case Probe::Result::Unknown: Net::Trace::Note("probe unknown peer"); ++unknown; break;
        case Probe::Result::Ineligible: Net::Trace::Note("probe ineligible"); ++ineligible; break;
        case Probe::Result::Stale: Net::Trace::Note("probe stale sequence"); ++stale; break;
        case Probe::Result::Authentication: Net::Trace::Note("probe authentication failed"); ++auth; break;
        case Probe::Result::Accepted: Net::Trace::Note("probe verified"); ++verified; break;
        }
    }
};

struct PeerCounts {
    u64 verified_probes{}, other_ip{}, rejected_sources{}, accepted_sources{}, verified_checks{};
    u64 wrong_ip{}, wrong_port{}, stale_source{};
};

struct SummonSample {
    s64 time;
    Net::Direct::Counts socket;
    Net::Receive::Stats::Sample rx;
    Net::Receive::Sends::Sample tx;
    FriendsMutex::Sample lock;
    ProbeCounts probes;
    PeerCounts peer;
};

struct SummonWindow {
    u64 id, serial;
    SummonSample baseline;
    Net::Trace::Cursor trace;
};

struct Peer : PeerCounts {
    std::string sender;
    s64 started_ms{};
    u64 address_seq{};
    u32 discovery_generation{};
    Probe::Route route;
    Probe::ReturnPath back;
    bool supports_back{};
    bool supports_checks{};
#ifdef BBVR_UDP_RELAY
    bool supports_relay{};
    Net::UdpRelay::Key relay_public{};
#endif
    Net::Direct::Endpoint ipv6{};
    Check::State direct;
    std::unique_ptr<SummonWindow> attempt;
    bool probe_reported{};
    bool correction_reported{};
    u64 account{};
    std::string pub;  // its internet address (STUN), dotted; empty: not known
    u16 pub_port{};   // ... and port there (host order)
    std::string lan;  // its home network address
    u16 lan_port{};
    bool strict{};    // its router gave two STUN servers two ports: direct connections may fail
    s64 seen_ms{};
};
constexpr s64 SignLifetimeMs = SignRefresh::LifetimeMs;
constexpr s64 ClaimRetryMs = 45'000; // Allow for discovery and the 16 s seat request.

struct Sign {
    std::string raw; // the game's create body
    json obj;
    std::string from;
    s64 seen_ms{};
    std::string bell;
    bool claimed{};
    std::string name;
    u64 recovery{};
    std::unique_ptr<SummonWindow> early;
};
// Display names are unique within a room, but discovery can move to another
// password while the room stays alive. Keep the host's process IDs with the
// exact roster revision that supplied them.
struct GuestOwner {
    std::string sender;
    std::string alternate;
    u16 port{};
    bool lan{};
};
using GuestOwners = std::map<std::string, GuestOwner>;
struct RemoteRoom {
    std::string owner;
    shadnet::CreateJoinRoomResponse details; // as its owner has it
    s64 seen_ms{};
    u64 revision{};
    std::string sender;
    GuestOwners owners{};
    bool open_walls{};
};

struct Login {
    explicit Login(const std::shared_ptr<ShadNet::ShadNetClient>& c) : client(c) {}
    std::weak_ptr<ShadNet::ShadNetClient> client;
    std::mutex dispatch;
    bool active{true}; // guarded by dispatch
};
using LoginPtr = std::shared_ptr<Login>;

constexpr s64 RoomLeaseMs = 120'000;
s64 LeaseMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
}

struct Seat {
    u64 ticket{};
    s64 seen_ms{};
    u32 id{}; // zero once the guest leaves, so delayed requests cannot re-open it
};

// A changed lease can arrive after Matching2 finished. The timer only needs
// to notice the change, all seat data still lives under g.mutex.
std::atomic<u32> guest_route_revision{};

struct GuestMembership {
    std::string name;
    u64 joined_at{};
    // Matching2 proofs belong to this incarnation of the seat only.
    u32 confirmed_addr_nbo{};
    u16 confirmed_port_nbo{};
    u32 verified_lan_nbo{};
    u16 verified_lan_port_nbo{};
    u32 previous_addr_nbo{};
    u16 previous_port_nbo{};
    u16 replacement_port_nbo{};
};

// A native teardown precedes the game thread's drop decision. Keep only the
// last split party's exact process IDs, for the same 120 s as DropNoteWindowNs.
struct RecoveryPeer {
    u64 room;
    Keys keys;
    std::string name;
    s64 until;
    bool host;
    bool listen;
};

struct State {
    std::map<std::string, RecoveryPeer> recovery;
    std::optional<Keys> pending_route;

    LoginPtr login;
    std::map<std::string, Seat> seats; // host-owned, keyed by the guest process ID
    u64 next_join{}, pending_join{}, pending_room{}, joined_ticket{};
    std::optional<shadnet::CreateJoinRoomResponse> seat_reply;
    GuestOwners seat_owners, joined_owners;
    bool seat_full{};
    u64 hosted_revision{}, seat_revision{}, joined_revision{};
    VR::Coop::Walls::Guests wall_guests{};
    bool seat_walls{};
    bool joined_delivered{};
    std::array<GuestMembership, 33> joined_members; // indexed by the game's member ID
    FriendsMutex mutex;
    bool started{false};
    bool router_ready{}; // the signed-in client allowed router discovery
    std::string name;
    std::string profile_name_base; // name tagged before signing in without discovery
    std::string name_typed;      // as the player chose it (a clash with a friend's adds digits)
    s64 start_tick_ms{};         // this run's start: a friend who started earlier keeps a shared name
    bool name_settled{false};    // signed in under `name`: it no longer changes
    bool clash_logged{false};
    u64 account{};
    u32 game_user{};             // the game's own UserId (its login)
    std::string session;         // the game's own SessionId
    u32 next_chara{};
    std::string me;              // this run's sender id
    u64 seq{};
    std::string service_base;
    DiscoveryRoute route;
    std::string ipv6;
    bool checks_enabled{};
    Clock::time_point summon_discovery_until{};
    bool mapping_enabled{};
    u16 mapped_port{};
    s64 mapped_until{};
    std::condition_variable_any mapping_changed;
    bool announce{false};       // a newcomer: say who we are soon
    bool room_changed{false};
    PasswordEdits passwords;
    std::string active_password; // normalized, so saving the same value leaves a live bell alone
    std::string switching_to; // remains set while the worker derives this password
    bool Switching() const { return !switching_to.empty(); }
    SignRefresh sign_refresh;
    // Learned from the relays.
    std::map<std::string, Peer> peers;              // by online name
    std::map<std::string, Sign> signs;              // by SessionId:UserId
    std::map<std::pair<u64, std::string>, s64> closed_rooms; // rejects reordered room and seat adverts
    std::map<u64, RemoteRoom> rooms;                // by room id
    ProbeCounts probes;
    std::unique_ptr<SummonWindow> early;
    std::string my_bell, my_claim;
    s64 claim_retry_ms{}; // Steady deadline, armed on first delivery to the game.
    u64 next_bell{};
    std::map<std::string, std::pair<u64, s64>> last_sign; // relay order per sender, including removal
    std::set<std::pair<std::string, u64>> seen;     // (sender, seq) already taken
    // Ours.
    std::string my_sign_key;                        // advertising (guest)
    // A clear during a room change retires the wire ID, but keeps the native
    // search until explicit replacement, silence, sign-out or lease expiry.
    bool PausedSign() const { return my_bell.empty() && !my_sign_key.empty(); }
    std::string host_from;                          // the host whose summon we took last (guest)
    std::string host_name;                          // his name: the same host after a restart (a new run
                                                    // has a new `from`)
    HostParty party;
    HostParty::Guests room_guests;
    s64 last_admission_ns{};
    std::array<s64, 32> admission_ns{}; // indexed by current member ID minus one
    u64 last_joined_room{}; // confirmed guest membership, retained through teardown
    u64 last_joined_ticket{};
    std::string seat_from; // sender of the pending ticket's accepted reply
    u32 ctx_id{};
    bool hosting{false};
    shadnet::CreateJoinRoomResponse room;           // the room we own
    u64 joined_room{};                              // the room we joined as a guest
    std::string joined_host, pending_host;
    // Only seats whose original password differs from discovery need a pinned route.
    // Host entries live exactly as long as the corresponding member ID.
    std::map<u32, Keys> host_routes;
    std::optional<Keys> guest_route;
    s64 joined_seen_ms{};
    u32 joined_member{};
};
State g;

// Called under g.mutex on a real summon or seat change, never on repeated
// presence packets. The guest already in the room needs a route too.
void PrioritizeDiscovery() {
    if (g.route.pub.empty())
        g.summon_discovery_until = Clock::now() + std::chrono::seconds(10);
}

// A seamless rejoin under way (SetSeamlessRejoin, refreshed every tick while a rejoin bell rings):
// our search ignores the map block and region, for our last partner's sign only. It lapses by
// itself 3 s after the last refresh (a quit to the title mid-rejoin leaves no tick to clear it).
std::atomic<s64> g_rejoin_any_until{0};
u64 g_rejoin_origin{}; // with g.mutex, as are all lookups of eligible signs
bool g_rejoin_same_area{};
bool RejoinAnyArea() {
    return UnixMs() < g_rejoin_any_until.load(std::memory_order_relaxed);
}

// Under g.mutex. Passive listeners accept only a late drop notice. A
// matchmaking exchange on this route requires an explicit native rejoin.
const Keys* RecoveryRoute(const std::string& sender) {
    if (g.recovery.empty() || !g_rejoin_origin || !RejoinAnyArea())
        return nullptr;
    const auto it = g.recovery.find(sender);
    if (it != g.recovery.end() && it->second.room == g_rejoin_origin && it->second.listen)
        return &it->second.keys;
    return nullptr;
}

const Keys& PeerKeys(const Peer& peer) {
    if (g.guest_route && peer.sender == g.host_from)
        return *g.guest_route;
    if (!g.host_routes.empty()) {
        const auto seat = g.seats.find(peer.sender);
        if (seat != g.seats.end()) {
            const auto route = g.host_routes.find(seat->second.id);
            if (route != g.host_routes.end())
                return route->second;
        }
    }
    if (const auto* route = RecoveryRoute(peer.sender))
        return *route;
    return g_keys_now;
}

// Membership outlives a password edit. Use the process that owns the seat,
// never just the display name (two password groups can use the same name).
bool LivePeer(const Peer& p) {
    if (g.joined_room && p.sender == g.host_from)
        return true;
    const auto seat = g.seats.find(p.sender);
    return g.hosting && seat != g.seats.end() && seat->second.id;
}

bool OtherOwner(const std::string& name, const std::string& from, bool split_only = false) {
    if (g.joined_room && name == g.joined_host && (!split_only || g.guest_route))
        return from != g.host_from;
    if (g.joined_room && !split_only && !g.joined_owners.empty()) {
        if (const auto it = g.joined_owners.find(name); it != g.joined_owners.end())
            return from != it->second.sender;
    }
    if (g.hosting) {
        for (const auto& member : g.room.members()) {
            if (member.npid() == name && member.member_id() > 1 &&
                (!split_only || g.host_routes.contains(member.member_id()))) {
                const auto seat = g.seats.find(from);
                return seat == g.seats.end() || seat->second.id != member.member_id();
            }
        }
    }
    return false;
}

// Our online name and what the game's own server would derive from it (the caller holds g.mutex).
void SetName(const std::string& name) {
    g.name = name;
    g.account = (Fnv64(g.name) & 0x0000FFFFFFFFFFFFull) | 1;
    g.game_user = 1000 + static_cast<u32>(Fnv64(g.name + "/user") % 900000);
    g.next_chara = g.game_user * 100;
    g.session = fmt::format("f-{}-{}", g.game_user, UnixMs() / 1000);
}

// ---- delayed work: replies come after the caller has recorded its request -----------------------
struct Worker {
    std::mutex mutex;
    std::condition_variable cv;
    std::multimap<Clock::time_point, std::function<void()>> jobs;
    std::thread thread;
    void Post(std::chrono::milliseconds delay, std::function<void()> job) {
        {
            std::lock_guard lock(mutex);
            jobs.emplace(Clock::now() + delay, std::move(job));
        }
        cv.notify_all();
    }
    void Run() {
        std::unique_lock lock(mutex);
        for (;;) {
            if (jobs.empty()) {
                cv.wait(lock);
                continue;
            }
            const auto at = jobs.begin()->first;
            if (Clock::now() < at) {
                cv.wait_until(lock, at);
                continue;
            }
            auto job = std::move(jobs.begin()->second);
            jobs.erase(jobs.begin());
            lock.unlock();
            job();
            lock.lock();
        }
    }
};
Worker g_worker;

SummonSample SampleSummon(PeerCounts peer = {}) {
    return {LeaseMs(), Net::Direct::Snapshot(), Net::Receive::socket_stats.Snapshot(),
            Net::Receive::direct_sends.Snapshot(), g.mutex.Snapshot(), g.probes, peer};
}

// The local serial also distinguishes re-arming the same bell following
// a network change. A delayed timer can only finish its own window.
std::unique_ptr<SummonWindow> BeginWindow(const std::string& bell, PeerCounts peer = {}) {
    static u64 serial = 0;
    return std::make_unique<SummonWindow>(SummonWindow{
        Probe::AttemptId(bell), ++serial, SampleSummon(peer), Net::Trace::timeline.Mark()});
}

// Group events into bounded lines. Times are relative to the start of
// this interval, not to when the writer happens to reach the file.
void WriteTimeline(u64 id, s64 start, bool armed, const Net::Trace::Batch& batch) {
    if (!batch.count && !batch.missed && !batch.omitted)
        return;
    const auto tag = fmt::format("summon {:016x} {} timeline", id, armed ? "armed" : "early");
    if (batch.missed || batch.omitted)
        COOP_NOTE(LOG_INFO, "{}: gaps (busy {}, omitted {})", tag, batch.missed, batch.omitted);
    std::string line;
    for (size_t i = 0; i < batch.count; ++i) {
        const auto& event = batch.events[i];
        using Net::Trace::Action;
        if (line.size() > 800) {
            COOP_NOTE(LOG_INFO, "{}: {}", tag, line);
            line.clear();
        }
        if (!line.empty())
            line += " | ";
        line += fmt::format("+{}ms ", event.time - start);
        if (event.family)
            line += fmt::format("IPv{} ", event.family);
        switch (event.action) {
        case Action::Received: line += "rx "; break;
        case Action::Sent: line += "sent "; break;
        case Action::Failed: line += "failed "; break;
        case Action::Deferred: line += "deferred "; break;
        case Action::Note: break;
        }
        line += event.label;
        if (event.value)
            line += fmt::format(" {}", event.value);
    }
    if (!line.empty())
        COOP_NOTE(LOG_INFO, "{}: {}", tag, line);
}

// This runs on the worker with owned snapshots only. In particular, logging
// a progress report must not make a concurrent UDP handler miss g.mutex.
void WriteWindow(const SummonWindow& window, std::string_view phase, const SummonSample& end,
                 bool armed, const Net::Trace::Batch& events) {
    const auto& w = window.baseline;
    const auto& before = w.socket;
    const auto& counts = end.socket;
    const auto& rx = end.rx;
    const auto& tx = end.tx;
    const auto& busy = end.lock;
    const auto tag = fmt::format("summon {:016x} {} +{}ms", window.id, phase, end.time - w.time);
    COOP_NOTE(LOG_INFO, "{}: IPv4 datagrams {}, receive errors [{}], IPv6 datagrams {}, "
              "receive errors [{}], malformed {}, unbound vport {}, poll gaps >=50ms {} ({} ms total)",
              tag, rx.ipv4.datagrams - w.rx.ipv4.datagrams, rx.ipv4.ErrorsSince(w.rx.ipv4),
              rx.ipv6.datagrams - w.rx.ipv6.datagrams, rx.ipv6.ErrorsSince(w.rx.ipv6),
              rx.malformed - w.rx.malformed, rx.unbound - w.rx.unbound,
              rx.stalled - w.rx.stalled, rx.stalled_ms - w.rx.stalled_ms);
    COOP_NOTE(LOG_INFO, "{}: Friends lock misses probe {}, check {}, source {}, return {}, retry {}. "
              "Holds >=5ms {} ({} ms total), >=100ms {}",
              tag, busy.probe - w.lock.probe, busy.check - w.lock.check, busy.source - w.lock.source,
              busy.back - w.lock.back, busy.retry - w.lock.retry, busy.slow - w.lock.slow,
              busy.slow_ms - w.lock.slow_ms, busy.long_holds - w.lock.long_holds);
    COOP_NOTE(LOG_INFO, "{}: socket sent probes {} errors [{}], challenges {} errors [{}], "
              "replies {} errors [{}], all UDP send errors {}",
              tag, tx.probes.datagrams - w.tx.probes.datagrams, tx.probes.ErrorsSince(w.tx.probes),
              tx.challenges.datagrams - w.tx.challenges.datagrams,
              tx.challenges.ErrorsSince(w.tx.challenges), tx.replies.datagrams - w.tx.replies.datagrams,
              tx.replies.ErrorsSince(w.tx.replies), counts.send_errors - before.send_errors);
    COOP_NOTE(LOG_INFO, "{}: socket received probes {}, checks {}, signaling {}. Probes verified {}, "
              "unknown peer {}, ineligible {}, stale sequence {}, authentication failed {}",
              tag, counts.probes - before.probes, counts.checks - before.checks,
              counts.signaling - before.signaling, end.probes.verified - w.probes.verified,
              end.probes.unknown - w.probes.unknown, end.probes.ineligible - w.probes.ineligible,
              end.probes.stale - w.probes.stale, end.probes.auth - w.probes.auth);
    COOP_NOTE(LOG_INFO, "{}: socket activation/offer sent {}/{}, send errors {}/{}, "
              "received {}/{}, queue drops {}, unverified IPv6 {}, no active owner {}, "
              "offer without matching link {}, pinned mismatch {}",
              tag, counts.activation_sent - before.activation_sent, counts.offer_sent - before.offer_sent,
              counts.activation_errors - before.activation_errors, counts.offer_errors - before.offer_errors,
              counts.activation_in - before.activation_in, counts.offer_in - before.offer_in,
              counts.queue_drops - before.queue_drops, counts.unverified_v6 - before.unverified_v6,
              counts.no_owner - before.no_owner, counts.no_link - before.no_link,
              counts.pinned_mismatch - before.pinned_mismatch);
    if (armed) {
        COOP_NOTE(LOG_INFO, "{}: peer verified probes {}, other IP {}, authenticated checks {}, "
                  "initial sources accepted {}, rejected {}, IP mismatch {}, port mismatch {}, stale {}",
                  tag, end.peer.verified_probes - w.peer.verified_probes, end.peer.other_ip - w.peer.other_ip,
                  end.peer.verified_checks - w.peer.verified_checks, end.peer.accepted_sources - w.peer.accepted_sources,
                  end.peer.rejected_sources - w.peer.rejected_sources, end.peer.wrong_ip - w.peer.wrong_ip,
                  end.peer.wrong_port - w.peer.wrong_port, end.peer.stale_source - w.peer.stale_source);
    }
    WriteTimeline(window.id, window.trace.start, armed, events);
}

// Under g.mutex, freeze the counters and advance the cursor before a peer
// can disappear or re-ring. The early interval ends exactly at the arm sample.
void ReportWindow(SummonWindow& window, std::string_view phase, const Peer* peer = nullptr,
                  const SummonWindow* boundary = nullptr) {
    const auto end = boundary ? boundary->baseline : SampleSummon(peer ? PeerCounts(*peer) : PeerCounts{});
    const auto events = Net::Trace::timeline.Read(
        window.trace, boundary ? boundary->trace : Net::Trace::timeline.Mark());
    g_worker.Post(std::chrono::milliseconds(0),
                  [window, phase = std::string(phase), end, armed = peer != nullptr, events] {
                      WriteWindow(window, phase, end, armed, events);
                  });
}

void FinishSummon(Peer& p, std::string_view reason) {
    if (auto window = std::move(p.attempt))
        ReportWindow(*window, reason, &p);
}

void RemovePeer(const std::string& name) {
    if (const auto it = g.peers.find(name); it != g.peers.end()) {
#ifdef BBVR_UDP_RELAY
        Net::UdpRelay::game_routes.Invalidate(name);
#endif
        FinishSummon(it->second, "peer removed");
        g.peers.erase(it);
    }
}

void EndGuestWindow() {
    if (auto early = std::move(g.early))
        ReportWindow(*early, "withdrawn before arm");
    if (g.my_bell.empty())
        return;
    for (auto& [_, peer] : g.peers) {
        if (peer.back.bell == g.my_bell && peer.attempt) {
            // Withdrawal can be a normal join handoff. Preserve late coverage.
            if (g.pending_join || g.joined_room)
                ReportWindow(*peer.attempt, "sign withdrawn", &peer);
            else
                FinishSummon(peer, "sign withdrawn");
        }
    }
}

void StartGuestWindow() {
    g.early = BeginWindow(g.my_bell);
    COOP_NOTE(LOG_INFO, "summon {:016x} guest sign opened", g.early->id);
    g_worker.Post(std::chrono::seconds(31), [bell = g.my_bell] {
        std::lock_guard lock(g.mutex);
        if (g.early && g.my_bell == bell)
            ReportWindow(*g.early, "waiting for claim");
    });
}

template <typename F>
void PostForLogin(const LoginPtr& login, std::chrono::milliseconds delay, F job) {
    if (!login) {
        return;
    }
    g_worker.Post(delay, [login, job = std::move(job)] {
        // Take ownership before the gate so the final client destructor runs outside it.
        if (auto client = login->client.lock()) {
            std::lock_guard lock(login->dispatch);
            if (login->active) {
                job(*client);
            }
        }
    });
}

// ---- the relays --------------------------------------------------------------------------------
// Two kinds, several at once; a message counts when any of them brings it (each carries a sender id
// and a counter, so a second copy is dropped):
//  - ntfy (https://ntfy.sh, or http://... on this PC for tests): POST /<topic>, and ONE long-lived
//    GET /<topic>/json stream (ntfy.sh allows a burst of 60 requests, then one every 5-10 s, and
//    bans addresses that keep asking: no polling, and our own sends are rationed).
//  - MQTT over a secure WebSocket (wss://broker.emqx.io:8084/mqtt): one connection, the topic
//    bbvr/<room>, QoS 0.
// Called with g.mutex held. A party can span multiple password edits.
std::vector<Keys> HostRoutes() {
    std::vector<Keys> routes;
    for (const auto& [_, keys] : g.host_routes) {
        if (std::none_of(routes.begin(), routes.end(), [&](const auto& k) { return k.topic == keys.topic; }))
            routes.push_back(keys);
    }
    return routes;
}

std::vector<std::string> TopicsNow() {
    std::lock_guard lock(g.mutex);
    std::vector<std::string> topics{g_keys_now.topic};
    for (const auto& keys : HostRoutes())
        topics.push_back(keys.topic);
    if (g.guest_route && std::find(topics.begin(), topics.end(), g.guest_route->topic) == topics.end())
        topics.push_back(g.guest_route->topic);
    for (const auto& [_, peer] : g.recovery) {
        if (peer.listen && std::find(topics.begin(), topics.end(), peer.keys.topic) == topics.end())
            topics.push_back(peer.keys.topic);
    }
    return topics;
}

// Borrow only while holding g.mutex. In the ordinary case there are no retained keys.
const Keys* PartyRoute(std::string_view topic) {
    if (g.guest_route && topic == g.guest_route->topic)
        return &*g.guest_route;
    for (const auto& [_, route] : g.host_routes) {
        if (topic == route.topic)
            return &route;
    }
    for (const auto& [_, peer] : g.recovery) {
        if (peer.listen && peer.keys.topic == topic)
            return &peer.keys;
    }
    return nullptr;
}

void Dispatch(const json& m, u32 generation, const Keys& keys);

bool Deliver(std::string_view topic, std::string_view sealed) {
    std::string plain;
    u32 generation;
    auto keys = KeysNow(&generation);
    if (keys.topic != topic) {
        std::lock_guard lock(g.mutex);
        const auto* route = PartyRoute(topic);
        if (!route)
            return false;
        keys = *route;
    }
    if (!Open(keys, sealed, plain)) {
        return false; // (not ours, or tampered with)
    }
    const json m = json::parse(plain, nullptr, false);
    if (m.is_object()) {
        // (A field of the wrong type, from a friend's other build or a bad message, makes
        // json::value() throw; on a relay thread that would end the game.)
        try {
            Dispatch(m, generation, keys);
        } catch (const json::exception& e) {
            LOG_WARNING(Lib_NpMatching2, "friends: a message we could not read was dropped ({})", e.what());
        }
    }
    return true;
}

struct Relay {
    std::string url;
    s64 refreshed_ms{0}; // its last (re)connect's discovery refresh (LeaseMs, under g.mutex)
    std::atomic<int> notes{0}; // coop.txt: connect / close lines written for this relay
    // (One that drops at once and comes back every few seconds, test.mosquitto.org since 12-10,
    // fills coop.txt: its first two connects and closes are written, then one line that says so.)
    bool Noted() {
        const int n = ++notes;
        if (n == 5) {
            Common::RenderDiagnostic::WriteCoop(
                fmt::format("relay {}: its further connects and closes are left out", url));
        }
        return n <= 4;
    }
    bool mqtt{};
    // ntfy: our own sends rationed (a burst of 20, then one every 6 s).
    std::mutex mutex;
    double tokens{20.0};
    Clock::time_point refilled{Clock::now()};
    // MQTT: the open connection.
    std::atomic<std::shared_ptr<httplib::ws::WebSocketClient>> ws;
    std::mutex subscription_mutex;
    std::vector<std::string> subscribed;
    u16 packet_id{};
    bool refresh_topics{}; // under mutex, consumed by this relay's sender
    std::condition_variable outbound_cv;
    enum class Scope { Discovery, Party, Withdrawal };
    struct Message {
        std::string topic, text;
        Scope scope{};
    };
    std::deque<Message> outbound;
    // ntfy: the open stream and its subscription revision, under mutex.
    httplib::Client* stream{nullptr};
    u32 stream_revision{};
    Net::RelayClock::Stream clock_stream; // under mutex, shared with this relay's sender

    bool Take() {
        std::lock_guard lock(mutex);
        const auto now = Clock::now();
        tokens = std::min(20.0, tokens + std::chrono::duration<double>(now - refilled).count() / 6.0);
        refilled = now;
        if (tokens < 1.0) {
            return false;
        }
        tokens -= 1.0;
        return true;
    }
};
std::vector<std::unique_ptr<Relay>> g_relays;
std::atomic<bool> g_live_password{false};
void StartDiscovery();

std::string HostOf(const std::string& url) {
    const size_t s = url.find("://");
    const size_t h = s == std::string::npos ? 0 : s + 3;
    const size_t e = url.find_first_of(":/", h);
    return url.substr(h, e == std::string::npos ? std::string::npos : e - h);
}

// MQTT 3.1.1, the four packets we need.
void PutLength(std::string& out, size_t n) {
    do {
        u8 byte = n % 128;
        n /= 128;
        out += static_cast<char>(byte | (n > 0 ? 0x80 : 0));
    } while (n > 0);
}
void PutString(std::string& out, std::string_view s) {
    out += static_cast<char>(s.size() >> 8);
    out += static_cast<char>(s.size() & 0xFF);
    out += s;
}
std::string MqttPacket(u8 head, const std::string& body) {
    std::string out(1, static_cast<char>(head));
    PutLength(out, body.size());
    return out + body;
}
// Serialize with connection setup, never with room state or another relay's I/O.
bool SyncSubscriptions(Relay* r, httplib::ws::WebSocketClient& ws) {
    const auto wanted = TopicsNow();
    const auto change = [&](const std::string& topic, bool add) {
        if (!++r->packet_id)
            ++r->packet_id;
        std::string body;
        body += static_cast<char>(r->packet_id >> 8);
        body += static_cast<char>(r->packet_id);
        PutString(body, "bbvr/" + topic);
        if (add)
            body += '\x00'; // QoS 0
        const auto packet = MqttPacket(add ? 0x82 : 0xA2, body);
        return ws.send(packet.data(), packet.size());
    };
    for (const auto& topic : wanted) {
        if (std::find(r->subscribed.begin(), r->subscribed.end(), topic) == r->subscribed.end() &&
            !change(topic, true))
            return false;
    }
    for (const auto& topic : r->subscribed) {
        if (std::find(wanted.begin(), wanted.end(), topic) == wanted.end() && !change(topic, false))
            return false;
    }
    r->subscribed = wanted;
    return true;
}

std::atomic<u32> g_stream_revision{0};

// No network I/O on the game thread. Coalesce rapid edits and seat retirements.
void RefreshSubscriptions() {
    ++g_stream_revision;
    for (auto& r : g_relays) {
        {
            std::lock_guard lock(r->mutex);
            if (!r->mqtt) {
                if (r->stream && r->stream_revision != g_stream_revision.load())
                    r->stream->stop();
                continue;
            }
            r->refresh_topics = true;
        }
        r->outbound_cv.notify_one();
    }
}

// With g.mutex held. A new login, a different party or expiry retires
// the route. Removing a duplicate subscription is handled by the relay.
void ClearRecovery() {
    if (!g.recovery.empty()) {
        g.recovery.clear();
        g_worker.Post(std::chrono::milliseconds(0), RefreshSubscriptions);
    }
}

void RememberRoute(const std::string& sender, const std::string& name, u64 room,
                   const Keys& keys, bool host, bool listen) {
    if (!g.login || !room || sender.empty() || name.empty())
        return;
    if (!g.recovery.empty() && g.recovery.begin()->second.room != room) {
        if (g_rejoin_origin && RejoinAnyArea() && g.recovery.begin()->second.room == g_rejoin_origin)
            return; // A partial replacement must not erase the other guest.
        ClearRecovery();
    }
    if (g.recovery.size() < 31 || g.recovery.contains(sender))
        g.recovery.insert_or_assign(sender, RecoveryPeer{room, keys, name, LeaseMs() + RoomLeaseMs, host, listen});
}

// With g.mutex held. Coalesce connection events until the next heartbeat.
void RefreshDiscovery() {
    g.announce = true;
    if (!g.my_bell.empty() && g.my_claim.empty()) {
        g.sign_refresh.requested = true;
    }
}

// A relay's (re)connect: the refresh above, at most once in 30 s. (A relay that drops and comes back
// every few seconds, test.mosquitto.org, sent a "here" and a sign each time to every relay, emptying
// ntfy's 20-message allowance, refilled one per 6 s: a friend on ntfy alone missed summons and room
// notes. Review 12-15.) A key change, a newcomer or a first ring still refresh at once.
// With g.mutex held (Relay::refreshed_ms is read and written only under it).
void RefreshOnConnect(Relay* r) {
    const s64 now = LeaseMs();
    if (r->refreshed_ms != 0 && now - r->refreshed_ms < 30'000) {
        return; // (this relay's quick reconnect: its first connect refreshed already)
    }
    r->refreshed_ms = now;
    RefreshDiscovery();
}

void ForgetSign() {
    EndGuestWindow();
    g.my_bell.clear();
    g.my_claim.clear();
    g.my_sign_key.clear();
    g.sign_refresh = {};
    g.claim_retry_ms = 0;
}

void MqttRun(Relay* r) {
    int backoff = 5;
    for (;;) {
        auto ws = std::make_shared<httplib::ws::WebSocketClient>(
            r->url, httplib::Headers{{"Sec-WebSocket-Protocol", "mqtt"}});
        ws->set_connection_timeout(8);
        ws->set_read_timeout(90);
        std::string buffer;
        if (ws->is_valid() && ws->connect()) {
            std::array<u8, 6> id{};
            RAND_bytes(id.data(), static_cast<int>(id.size()));
            std::string connect;
            PutString(connect, "MQTT");
            connect += '\x04';                     // 3.1.1
            connect += '\x02';                     // a clean session
            connect += '\x00', connect += '\x3C';  // keep alive 60 s
            PutString(connect, "bbvr" + Hex(id.data(), id.size()));
            // A live password edit must see this connection if it used the old topic.
            // Serialize the initial subscription and publication of ws with live resubscription.
            std::unique_lock subscription(r->subscription_mutex);
            r->subscribed.clear();
            const auto c = MqttPacket(0x10, connect);
            if (ws->send(c.data(), c.size()) && SyncSubscriptions(r, *ws)) {
                r->ws = ws;
                subscription.unlock();
                // Either player can ring before the first subscription is ready.
                {
                    std::lock_guard lock(g.mutex);
                    RefreshOnConnect(r);
                }
                backoff = 5;
                LOG_INFO(Lib_NpMatching2, "friends: relay {} connected (MQTT)", HostOf(r->url));
                if (r->Noted()) {
                    Common::RenderDiagnostic::WriteCoop(fmt::format("relay {} connected (MQTT)", HostOf(r->url)));
                }
                std::atomic<bool> stop{false};
                std::thread ping([ws, &stop] {
                    for (int i = 0; !stop; ++i) {
                        std::this_thread::sleep_for(std::chrono::seconds(1));
                        if (i % 40 == 39) {
                            const char p[2] = {static_cast<char>(0xC0), 0};
                            ws->send(p, 2);
                        }
                    }
                });
                std::string msg;
                while (ws->read(msg) != httplib::ws::ReadResult::Fail) {
                    buffer += msg;
                    // Whole packets: [head][remaining length varint][body].
                    for (;;) {
                        size_t n = 0, mult = 1, at = 1;
                        bool whole = false;
                        while (at < buffer.size() && at < 5) {
                            const u8 byte = static_cast<u8>(buffer[at++]);
                            n += (byte & 127) * mult;
                            mult *= 128;
                            if ((byte & 0x80) == 0) {
                                whole = true;
                                break;
                            }
                        }
                        if (!whole || buffer.size() < at + n) {
                            break;
                        }
                        const u8 type = static_cast<u8>(buffer[0]) >> 4;
                        const std::string body = buffer.substr(at, n);
                        buffer.erase(0, at + n);
                        if (type == 3 && body.size() >= 2) { // PUBLISH (QoS 0: no packet id)
                            const size_t tlen = (static_cast<u8>(body[0]) << 8) | static_cast<u8>(body[1]);
                            if (body.size() >= 2 + tlen) {
                                const auto topic = std::string_view(body).substr(2, tlen);
                                if (topic.starts_with("bbvr/"))
                                    Deliver(topic.substr(5), std::string_view(body).substr(2 + tlen));
                            }
                        }
                    }
                }
                r->ws.store(nullptr);
                stop = true;
                ping.join();
                LOG_INFO(Lib_NpMatching2, "friends: relay {} closed (MQTT)", HostOf(r->url));
                if (r->Noted()) {
                    Common::RenderDiagnostic::WriteCoop(fmt::format("relay {} closed (MQTT)", HostOf(r->url)));
                }
            }
        } else {
            COOP_NOTE(LOG_WARNING, "relay {} not reachable (MQTT)", HostOf(r->url));
        }
        std::this_thread::sleep_for(std::chrono::seconds(backoff));
        backoff = std::min(backoff * 2, 60);
    }
}

std::pair<std::string, std::string> SplitBase(const std::string& url) {
    // ("https://ntfy.sh", "") or ("http://127.0.0.1:31600", "/path-prefix")
    const size_t s = url.find("://");
    const size_t p = url.find('/', s == std::string::npos ? 0 : s + 3);
    return p == std::string::npos ? std::pair{url, std::string{}} : std::pair{url.substr(0, p), url.substr(p)};
}

// Never take time from a streamed "message": it may be minutes old.
// A direct reply to our own POST can corroborate a pending stream reading.
// (TEST VR_COOP_TEST_CLOCK_NOFIX=1: the clock is never corrected, as before.)
void LearnRelayClock(Relay* r, const json& ev, std::string_view published_topic = {}) {
    namespace RC = Net::RelayClock;
    const auto kind = ev.find("event");
    const auto time = ev.find("time");
    if (kind == ev.end() || !kind->is_string() || time == ev.end() || !time->is_number_integer())
        return;
    const auto& name = kind->get_ref<const std::string&>();
    const bool reply = !published_topic.empty();
    if (reply) {
        const auto topic = ev.find("topic");
        if (name != "message" || topic == ev.end() || !topic->is_string() ||
            topic->get_ref<const std::string&>() != published_topic)
            return;
    } else if (name != "open" && name != "keepalive") {
        return;
    }
    static const bool off = !Env("VR_COOP_TEST_CLOCK_NOFIX").empty();
    if (off)
        return;
    static std::mutex mutex;
    static RC::Estimate estimate;
    s64 before = 0, now = 0;
    {
        std::scoped_lock lock(mutex, r->mutex);
        const auto sample = reply ? RC::Sample::PublishReply
                                  : name == "open" ? RC::Sample::Open : RC::Sample::Keepalive;
        const auto reading = estimate.Observe(r->clock_stream, RC::SystemSeconds(), LeaseMs(),
                                              time->get<s64>(), sample);
        if (!reading)
            return;
        now = RC::Correction(*reading);
        before = RC::correction_s.exchange(now);
    }
    if (now == before)
        return;
    if (std::llabs(now - before) >= RC::Tolerance) {
        // A sign or presence message already sent on MQTT may have had the wrong timestamp.
        std::lock_guard lock(g.mutex);
        RefreshDiscovery();
    }
    if (now == 0) {
        COOP_NOTE(LOG_INFO, "this PC's clock agrees with the relay's again");
    } else if (before == 0 || std::llabs(now - before) >= RC::Tolerance) {
        COOP_NOTE(LOG_WARNING,
                  "this PC's clock is {} s {} by the relay's time: Friends and UDP relay "
                  "requests use the corrected time",
                  std::llabs(now), now > 0 ? "behind" : "ahead");
    }
}

void NtfyRun(Relay* r) {
    const auto [base, prefix] = SplitBase(r->url);
    // Let the stream choose the time window before we have a clock sample.
    constexpr auto recent = "45s";
    std::string since = recent;
    int backoff = 5;
    for (;;) {
        httplib::Client cli(base);
        cli.set_connection_timeout(8);
        cli.set_read_timeout(120); // (ntfy sends a keepalive event every 45 s)
        std::string partial;
        bool opened = false; // (coop.txt: the stream answered)
        const auto t0 = Clock::now();
        // A new room (Rekey) ends this stream; the next one asks for the new room at once.
        const u32 gen = g_stream_revision.load();
        const auto topics = TopicsNow();
        const auto path = fmt::format("{}/{}/json?since={}", prefix, fmt::join(topics, ","), since);
        {
            std::lock_guard lock(r->mutex);
            if (gen != g_stream_revision.load()) {
                since = recent;
                continue;
            }
            r->stream_revision = gen;
            r->clock_stream.requested_ms = LeaseMs();
            r->stream = &cli;
        }
        const auto res = cli.Get(path,
                                 [&](const char* data, size_t len) {
                                     if (g_stream_revision.load() != gen) {
                                         return false;
                                     }
                                     if (!opened) {
                                         opened = true;
                                         {
                                             std::lock_guard lock(g.mutex);
                                             RefreshOnConnect(r);
                                         }
                                         COOP_NOTE(LOG_INFO, "relay {} connected (ntfy)", HostOf(r->url));
                                     }
                                     partial.append(data, len);
                                     size_t nl;
                                     while ((nl = partial.find('\n')) != std::string::npos) {
                                         json ev = json::parse(partial.substr(0, nl), nullptr, false);
                                         partial.erase(0, nl + 1);
                                         if (ev.is_object())
                                             LearnRelayClock(r, ev);
                                         if (!ev.is_object() || ev["event"] != "message" ||
                                             !ev["message"].is_string())
                                             continue;
                                         if (ev["id"].is_string())
                                             since = ev["id"].get<std::string>();
                                         const auto& text = ev["message"].get_ref<const std::string&>();
                                         if (ev["topic"].is_string())
                                             Deliver(ev["topic"].get_ref<const std::string&>(), text);
                                         else if (topics.size() == 1)
                                             Deliver(topics.front(), text);
                                     }
                                     return true;
                                 });
        {
            std::lock_guard lock(r->mutex);
            r->stream = nullptr;
            r->clock_stream = {};
        }
        if (g_stream_revision.load() != gen) {
            since = recent;
            backoff = 5;
            continue;
        }
        if (std::chrono::duration_cast<std::chrono::seconds>(Clock::now() - t0).count() > 60) {
            backoff = 5; // it was up a while: a dropped stream, not a refusal
        } else {
            COOP_NOTE(LOG_WARNING, "relay {} stream ended ({}): again in {} s", HostOf(r->url),
                        res ? std::to_string(res->status) : httplib::to_string(res.error()), backoff);
        }
        std::this_thread::sleep_for(std::chrono::seconds(backoff));
        backoff = std::min(backoff * 2, 60);
    }
}

// Each relay owns its outbound I/O. A stalled service cannot delay local replies or
// the other relays. The queue is bounded even when a remote socket stops reading.
void RelaySender(Relay* r) {
    const auto [base, prefix] = SplitBase(r->url);
    for (;;) {
        Relay::Message m;
        bool check_clock;
        {
            std::unique_lock lock(r->mutex);
            r->outbound_cv.wait(lock, [&] { return r->refresh_topics || !r->outbound.empty(); });
            if (r->refresh_topics) {
                r->refresh_topics = false;
                lock.unlock();
                std::lock_guard subscription(r->subscription_mutex);
                if (auto ws = r->ws.load())
                    SyncSubscriptions(r, *ws);
                continue;
            }
            m = std::move(r->outbound.front());
            r->outbound.pop_front();
            check_clock = !r->mqtt && r->clock_stream.NeedsReply();
        }
        if (m.scope != Relay::Scope::Withdrawal && m.topic != KeysNow().topic) {
            if (m.scope != Relay::Scope::Party)
                continue;
            std::lock_guard lock(g.mutex);
            if (!PartyRoute(m.topic))
                continue;
        }
        if (r->mqtt) {
            if (auto ws = r->ws.load()) {
                std::string body;
                PutString(body, "bbvr/" + m.topic);
                body += m.text;
                const auto packet = MqttPacket(0x30, body);
                ws->send(packet.data(), packet.size());
            }
        } else {
            httplib::Client cli(base);
            cli.set_connection_timeout(5);
            cli.set_read_timeout(8);
            cli.set_write_timeout(8);
            const auto started = check_clock ? LeaseMs() : 0;
            const auto res = cli.Post(prefix + "/" + m.topic, m.text, "text/plain");
            if (!res || res->status / 100 != 2) {
                COOP_NOTE(LOG_WARNING, "relay {} refused a message ({})", HostOf(r->url),
                            res ? std::to_string(res->status) : httplib::to_string(res.error()));
            } else if (check_clock && LeaseMs() - started <= 2000 && !res->body.empty() &&
                       res->body.size() <= 8192) {
                const auto reply = json::parse(res->body, nullptr, false);
                if (reply.is_object())
                    LearnRelayClock(r, reply, m.topic);
            }
        }
    }
}

bool MqttConnected() {
    return std::any_of(g_relays.begin(), g_relays.end(), [](const auto& r) {
        return r->mqtt && r->ws.load();
    });
}

// TEST (VR_COOP_NET_CUT=<from s>,<for s>, as p2p_sockets.cpp): our relay messages thrown away in
// that window too, counted from this copy's start (a dropped connection takes both links).
const s64 g_cut_base = UnixMs();
bool TestCut() {
    static const std::pair<s64, s64> cut = [] {
        double from = 0, length = 0;
        const char* v = std::getenv("VR_COOP_NET_CUT");
        if (v == nullptr || std::sscanf(v, "%lf,%lf", &from, &length) != 2 || length <= 0) {
            return std::pair<s64, s64>{0, 0};
        }
        return std::pair<s64, s64>{static_cast<s64>(from * 1000), static_cast<s64>((from + length) * 1000)};
    }();
    if (cut.second == 0) {
        return false;
    }
    const s64 at = UnixMs() - g_cut_base;
    return at >= cut.first && at < cut.second;
}

// Allocate the sequence under g.mutex. A later cancellation will always
// outrank an earlier sign, even if encryption completes out of order.
void Stamp(json& msg) {
    // Here() messages can be queued for several seconds. Snapshot the route
    // with the sequence so a retried claim or seat request cannot supersede
    // a newer STUN announcement with its original LAN-only address.
    const auto stamp = Net::RelayClock::MessageTime(UnixMs());
    if (auto lan = msg.find("lan"); lan != msg.end()) {
        const auto tick = LeaseMs();
        const bool mapped = g.mapped_until > tick;
        msg["since"] = stamp - (tick - g.start_tick_ms);
        *lan = g.route.lan;
        msg["lan_port"] = g.route.lan_port;
        msg["pub"] = g.route.pub;
        msg["pub_port"] = mapped ? g.mapped_port : g.route.pub_port;
        msg["strict"] = g.route.strict;
#ifdef BBVR_UDP_RELAY
        const auto& routes = Net::UdpRelay::game_routes;
        if (routes.Enabled()) {
            msg["udp_relay"] = routes.Config().Auto() ? 3 : 2;
            if (routes.Config().Auto()) {
                msg["relay_key"] = ToB64(routes.PublicKey().data(), 32);
                msg["relay_pin"] = Hex(routes.Config().server_key.data(), 16);
            }
        }
#endif
        if (g.checks_enabled)
            msg["checks"] = 1;
        else
            msg.erase("checks");
        if (!g.ipv6.empty())
            msg["ipv6"] = g.ipv6;
        else
            msg.erase("ipv6");
        if (mapped)
            msg["mapped"] = true;
        const Probe::PublicPorts ports{g.route.pub_port, g.route.alternate_port};
        if (const u16 backup = ports.Backup(mapped ? g.mapped_port : g.route.pub_port))
            msg["alt_port"] = backup;
    }
    msg["v"] = 1;
    msg["from"] = g.me;
    msg["seq"] = ++g.seq;
    msg["t"] = stamp;
}

// The legacy packet logger masks dotted IPv4 only.
std::string RelayLogText(json message) {
    if (message.is_object()) {
        message.erase("ipv6");
        // Older clients can include the native group code in their summon JSON.
        message.erase("raw");
    }
    return message.dump();
}

void SendToRelays(const Keys& keys, const json& msg, bool mqtt_only,
                  Relay::Scope scope = Relay::Scope::Discovery) {
    const auto text = Seal(keys, msg.dump());
    if (text.empty()) {
        return;
    }
    if (Net::PacketLogOn()) {
        Net::PacketLogLine(mqtt_only ? "RELAY OUT (mqtt only)" : "RELAY OUT", RelayLogText(msg));
    }
    for (auto& rp : g_relays) {
        Relay* r = rp.get();
        if (r->mqtt ? !r->ws.load() : mqtt_only || !r->Take()) {
            continue;
        }
        {
            std::lock_guard lock(r->mutex);
            if (r->outbound.size() >= 64) {
                continue;
            }
            r->outbound.push_back({keys.topic, text, scope});
        }
        r->outbound_cv.notify_one();
    }
}

void PublishParty(json msg, const std::vector<Keys>& routes) {
    if (!Enabled() || TestCut())
        return;
    {
        std::lock_guard lock(g.mutex);
        Stamp(msg);
    }
    for (const auto& keys : routes)
        SendToRelays(keys, msg, false, Relay::Scope::Party);
}

void Publish(json msg, bool mqtt_only = false, std::optional<u32> generation = {},
             const std::string& recipient = {}) {
    if (!Enabled() || TestCut()) {
        return;
    }
    Keys keys;
    auto scope = Relay::Scope::Discovery;
    {
        std::lock_guard lock(g.mutex);
        // Stop queued matchmaking retries as soon as the edit is submitted.
        if (generation && (g.Switching() || *generation != g_keys_gen.load(std::memory_order_relaxed))) {
            return;
        }
        if (const auto* route = recipient.empty() ? nullptr : RecoveryRoute(recipient)) {
            keys = *route;
            scope = Relay::Scope::Party;
        } else {
            keys = g_keys_now;
        }
        if (!recipient.empty() && g_rejoin_origin && RejoinAnyArea())
            msg["rejoin"] = g_rejoin_origin;
        Stamp(msg);
    }
    SendToRelays(keys, msg, mqtt_only, scope);
}

// Discovery moves immediately. Each live seat keeps its admission route through
// subsequent edits, including when the host admits someone from the new group.
void ApplyRoomKeys(const Keys& k, u64 revision, std::string password) {
    std::string old_topic;
    bool start_mapping = false;
    {
        std::lock_guard lock(g.mutex);
        if (revision != g.passwords.revision) {
            return; // The player replaced or cleared this password during derivation.
        }
        g.active_password = std::move(password);
        g.switching_to.clear();
        {
            std::lock_guard keys_lock(g_keys_mutex);
            old_topic = g_keys_now.topic;
            if (k.topic == old_topic) {
                return;
            }
            if (g.joined_room && !g.guest_route)
                g.guest_route = g_keys_now;
            if (g.guest_route && g.guest_route->topic == k.topic)
                g.guest_route.reset();
            for (const auto& [_, seat] : g.seats) {
                if (seat.id)
                    g.host_routes.try_emplace(seat.id, g_keys_now);
            }
            std::erase_if(g.host_routes, [&](const auto& entry) { return entry.second.topic == k.topic; });
            g_keys_now = k;
            g_keys_gen.fetch_add(1, std::memory_order_relaxed);
        }
        for (auto& [_, peer] : g.peers)
            FinishSummon(peer, "group changed");
        std::erase_if(g.peers, [](const auto& e) { return !LivePeer(e.second); });
        if (g.peers.empty())
            g.mapped_until = 0;
        g.mapping_changed.notify_all();
        ClearRecovery();
        g.signs.clear();
        std::erase_if(g.rooms, [](const auto& e) { return e.first != g.joined_room; });
        g.closed_rooms.clear();
        g.last_sign.clear();
        // The old bell was retired at submission. A bell rung since then
        // belongs to these keys, even if the game never polls it again.
        RefreshDiscovery();
        g.room_changed = true;
        if (old_topic.empty()) {
            // The local glyph service is already signed in. Publish the first real
            // keys before allowing any requests to leave this machine.
            g_live_password.store(true, std::memory_order_release);
            start_mapping = g.router_ready;
        }
    }
    if (old_topic.empty()) {
        std::thread(StartDiscovery).detach();
        if (start_mapping)
            StartRouterMapping();
        return;
    }
    RefreshSubscriptions();
    LOG_INFO(Lib_NpMatching2, "friends: a new password from the VR page: room {}...",
             k.topic.substr(0, 10));
}

void RunPasswordEdits() {
    for (;;) {
        std::unique_lock lock(g.mutex);
        auto [revision, password] = g.passwords.Take();
        lock.unlock();
        if (password.empty()) {
            return;
        }
        const auto keys = DeriveKeys(password);
        ApplyRoomKeys(keys, revision, std::move(password));
    }
}

// ---- where we can be reached (STUN, RFC 5389) ----------------------------------------------------
struct StunAsk {
    std::array<u8, 12> txn{};
    u32 destination{};
    std::string mapped;
    u16 mapped_port{};
    bool done{};
};
std::mutex g_stun_mutex;
std::condition_variable g_stun_cv;
std::vector<StunAsk> g_stun_asks;

std::string Dotted(u32 addr_nbo) {
    const auto b = reinterpret_cast<const u8*>(&addr_nbo);
    return fmt::format("{}.{}.{}.{}", b[0], b[1], b[2], b[3]);
}

bool HasCurrentBell(const Peer& p, s64 now);
void OnCheck(Check::Endpoint source, const u8* bytes, size_t size);
Probe::Result TryAlternate(Peer& p, Check::Endpoint source, const Probe::Packet& packet, s64 now);

// Never stall the game socket behind relay handling. A missed probe is retried.
void OnStun(u32 addr, u16 port, const u8* d, size_t n) {
    if (Probe::Sequence(std::span<const u8>{d, n})) {
        std::unique_lock lock(g.mutex, std::try_to_lock);
        if (!lock || g.route.pub.empty()) {
            if (!lock) {
                ++g.mutex.missed_probe;
                Net::Trace::Note("probe lock busy");
            } else
                g.probes.Record(Probe::Result::Ineligible);
            return;
        }
        Probe::Packet packet;
        std::memcpy(packet.data(), d, packet.size());
        const auto ip = Dotted(addr);
        const auto now = LeaseMs();
        // Count a datagram once, even with several peers behind one router.
        // A successful match wins over earlier rejected candidates.
        auto result = Probe::Result::Unknown;
        for (auto& [name, p] : g.peers) {
            const bool lan = p.pub == g.route.pub && ip == p.lan && ntohs(port) == p.lan_port;
            const auto path = lan ? Probe::Path::Lan : p.pub == g.route.pub ? Probe::Path::SharedWan
                                                                      : Probe::Path::Internet;
            if (!lan && p.pub != ip) {
                result = std::max(result, TryAlternate(p, {addr, port}, packet, now));
                continue;
            }
            const auto match = p.pub_port
                ? p.route.Inspect(packet, PeerKeys(p).key, p.sender, g.me, ntohs(port), now, path)
                : Probe::Result::Ineligible;
            result = std::max(result, match);
            if (match != Probe::Result::Accepted)
                continue;
            ++p.verified_probes;
            if (lan)
                break;
            const bool changed = p.route.port != p.pub_port;
            if (!p.probe_reported || (changed && !p.correction_reported)) {
                p.probe_reported = true;
                p.correction_reported |= changed;
                g_worker.Post(std::chrono::milliseconds(0), [peer = name, changed] {
                    COOP_NOTE(LOG_INFO, "verified UDP probe from {} ({})", peer,
                              changed ? "observed port differs from advertised port" : "advertised port matches");
                });
            }
            break;
        }
        g.probes.Record(result);
        return;
    }
    if (n < 20 || d[0] != 0x01 || d[1] != 0x01) {
        return; // only a Binding success response
    }
    std::lock_guard lock(g_stun_mutex);
    for (auto& a : g_stun_asks) {
        if (a.done || std::memcmp(a.txn.data(), d + 8, 12) != 0) {
            continue;
        }
        for (size_t at = 20; at + 4 <= n;) {
            const u16 type = static_cast<u16>((d[at] << 8) | d[at + 1]);
            const u16 len = static_cast<u16>((d[at + 2] << 8) | d[at + 3]);
            const u8* v = d + at + 4;
            if (at + 4 + len > n) {
                break;
            }
            if ((type == 0x0020 || type == 0x0001) && len >= 8 && v[1] == 0x01) {
                u16 port = static_cast<u16>((v[2] << 8) | v[3]);
                u32 ip = (static_cast<u32>(v[4]) << 24) | (static_cast<u32>(v[5]) << 16) |
                         (static_cast<u32>(v[6]) << 8) | v[7];
                if (type == 0x0020) {
                    port ^= 0x2112;
                    ip ^= 0x2112A442u;
                }
                // A private mapping cannot replace a usable result from the
                // other server or stop retries when neither found a public IP.
                const Net::Router::Ip address{u8(ip >> 24), u8(ip >> 16), u8(ip >> 8), u8(ip)};
                if (port && Net::Router::PublicCandidate(address)) {
                    a.mapped = Dotted(htonl(ip));
                    a.mapped_port = port;
                    a.done = true;
                    if (type == 0x0020)
                        break; // Prefer a usable XOR-MAPPED-ADDRESS.
                }
            }
            at += 4 + ((len + 3u) & ~3u);
        }
    }
    g_stun_cv.notify_all();
}

u32 Resolve(const std::string& host) {
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    addrinfo* res = nullptr;
    if (getaddrinfo(host.c_str(), nullptr, &hints, &res) != 0 || res == nullptr) {
        return 0;
    }
    const u32 addr = reinterpret_cast<sockaddr_in*>(res->ai_addr)->sin_addr.s_addr;
    freeaddrinfo(res);
    return addr;
}

void CloseUdp(decltype(::socket(0, 0, 0)) s) {
#ifdef _WIN32
    ::closesocket(s);
#else
    ::close(s);
#endif
}

// The home network address: the one this PC would send to the internet from (nothing is sent).
std::string LanAddress(u32 destination) {
    const auto s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == static_cast<net_socket>(-1))
        return {};
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_port = htons(53);
    to.sin_addr.s_addr = destination ? destination : htonl(0x08080808);
    std::string out;
    if (::connect(s, reinterpret_cast<sockaddr*>(&to), sizeof(to)) == 0) {
        sockaddr_in me{};
        socklen_t len = sizeof(me);
        if (::getsockname(s, reinterpret_cast<sockaddr*>(&me), &len) == 0 &&
            me.sin_addr.s_addr != 0 && (ntohl(me.sin_addr.s_addr) >> 24) != 127) {
            out = Dotted(me.sin_addr.s_addr);
        }
    }
    CloseUdp(s);
    return out;
}

// Ask the OS which address it would use for global IPv6. UDP connect
// selects a route locally. No packet is sent and no DNS is needed.
std::string LocalIPv6() {
    const auto socket = ::socket(AF_INET6, SOCK_DGRAM, IPPROTO_UDP);
    if (socket == static_cast<net_socket>(-1))
        return {};
    sockaddr_in6 to{}, local{};
    to.sin6_family = AF_INET6;
    to.sin6_port = htons(53);
    inet_pton(AF_INET6, "2606:4700:4700::1111", &to.sin6_addr);
    socklen_t size = sizeof(local);
    std::string result;
    if (::connect(socket, reinterpret_cast<sockaddr*>(&to), sizeof(to)) == 0 &&
        ::getsockname(socket, reinterpret_cast<sockaddr*>(&local), &size) == 0) {
        Net::Direct::Address6 ip{};
        std::memcpy(ip.data(), &local.sin6_addr, ip.size());
        char address[INET6_ADDRSTRLEN]{};
        if (Net::Direct::Global(ip) && inet_ntop(AF_INET6, &local.sin6_addr, address, sizeof(address)))
            result = address;
    }
    CloseUdp(socket);
    return result;
}

std::vector<std::string> StunServers() {
    std::string list = Setting("BBVR_FRIENDS_STUN", "friends_stun");
    if (list.empty()) {
        list = "stun.l.google.com:19302,stun.cloudflare.com:3478";
    }
    std::vector<std::string> out;
    for (size_t pos = 0; pos < list.size();) {
        const size_t end = list.find(',', pos);
        out.push_back(list.substr(pos, end == std::string::npos ? std::string::npos : end - pos));
        pos = end == std::string::npos ? list.size() : end + 1;
    }
    return out;
}

// Asks each STUN server from the game's own UDP port (a separate socket on one-PC tests, where the
// game's port is bound to 127.0.0.1 and cannot reach the internet: then only the address counts).
bool AskStun() {
    const bool loopback = Net::P2PIsLoopbackOnly();
    const std::vector<std::string> servers = StunServers();
    {
        std::lock_guard lock(g_stun_mutex);
        g_stun_asks.assign(servers.size(), {});
        for (auto& a : g_stun_asks) {
            RAND_bytes(a.txn.data(), static_cast<int>(a.txn.size()));
        }
    }
    const auto own = loopback ? ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP) : decltype(::socket(0, 0, 0)){};
    std::string ipv6;
    if (!loopback) {
        Net::P2PSetStunHandler(&OnStun);
        ipv6 = LocalIPv6();
        if (!Net::Direct::Start(&OnCheck, !ipv6.empty()))
            ipv6.clear();
    }
    for (size_t i = 0; i < servers.size(); ++i) {
        const size_t colon = servers[i].rfind(':');
        const std::string host = servers[i].substr(0, colon);
        const u16 port = static_cast<u16>(std::atoi(servers[i].substr(colon + 1).c_str()));
        const u32 addr = Resolve(host);
        if (addr == 0 || port == 0) {
            LOG_WARNING(Lib_NpMatching2, "friends: STUN server {} not found", servers[i]);
            continue;
        }
        std::array<u8, 20> req{0x00, 0x01, 0x00, 0x00, 0x21, 0x12, 0xA4, 0x42};
        {
            std::lock_guard lock(g_stun_mutex);
            g_stun_asks[i].destination = addr;
            std::memcpy(req.data() + 8, g_stun_asks[i].txn.data(), 12);
        }
        for (int k = 0; k < 2; ++k) {
            if (loopback) {
                sockaddr_in to{};
                to.sin_family = AF_INET;
                to.sin_addr.s_addr = addr;
                to.sin_port = htons(port);
                ::sendto(own, reinterpret_cast<const char*>(req.data()), 20, 0, reinterpret_cast<sockaddr*>(&to),
                         sizeof(to));
            } else {
                Net::P2PSendRaw(req.data(), 20, addr, htons(port));
            }
        }
    }
    const auto all_done = [] {
        return std::all_of(g_stun_asks.begin(), g_stun_asks.end(), [](const auto& a) { return a.done; });
    };
    if (loopback) {
        const auto until = Clock::now() + std::chrono::seconds(2);
        std::array<u8, 512> buf{};
        while (Clock::now() < until) {
            fd_set set;
            FD_ZERO(&set);
            FD_SET(own, &set);
            timeval tv{0, 200000};
            if (::select(static_cast<int>(own + 1), &set, nullptr, nullptr, &tv) > 0) {
                sockaddr_in from{};
                socklen_t len = sizeof(from);
                const auto n = ::recvfrom(own, reinterpret_cast<char*>(buf.data()), static_cast<int>(buf.size()), 0,
                                          reinterpret_cast<sockaddr*>(&from), &len);
                if (n > 0) {
                    OnStun(from.sin_addr.s_addr, from.sin_port, buf.data(), static_cast<size_t>(n));
                }
            }
            std::lock_guard lock(g_stun_mutex);
            if (all_done()) {
                break;
            }
        }
        CloseUdp(own);
    } else {
        std::unique_lock lock(g_stun_mutex);
        g_stun_cv.wait_for(lock, std::chrono::seconds(2), all_done);
    }
    DiscoveryRoute route;
    Probe::PublicPorts candidates;
    u32 destination = 0;
    std::set<u16> ports;
    bool different_ips = false;
    int answered = 0;
    {
        std::lock_guard lock(g_stun_mutex);
        for (const auto& a : g_stun_asks) {
            if (a.done && a.destination) {
                ++answered;
                destination = a.destination;
                different_ips |= !route.pub.empty() && route.pub != a.mapped;
                candidates.Add(a.mapped_port, route.pub == a.mapped);
                route.pub = a.mapped;
                ports.insert(a.mapped_port);
            }
        }
    }
    if (!destination) {
        std::lock_guard lock(g.mutex);
        destination = g.route.stun_addr; // keep the same route on a transient timeout
    }
    route.lan = loopback ? std::string{"127.0.0.1"} : LanAddress(destination);
    route.lan_port = Net::GetP2PConfiguredPort();
    const bool have_lan = !route.lan.empty();
    if (answered) {
        route.stun_addr = destination;
        route.pub_port = loopback ? route.lan_port : candidates.primary;
        route.alternate_port = loopback ? 0 : candidates.alternate;
        route.strict = !loopback && ports.size() > 1;
    }
    u16 mapped_port = 0;
    {
        std::lock_guard lock(g.mutex);
        const auto change = route.Reconcile(g.route);
        if (change.reset_paths) {
            // A delayed mapping request belongs to the old network.
            for (auto& [_, peer] : g.peers) {
                if (!g.route.pub.empty()) {
                    FinishSummon(peer, "local network changed");
                    peer.back = {};
                }
                peer.route.ForgetPaths();
                if (!peer.direct.route || !peer.direct.route->physical.IsV6() || ipv6 != g.ipv6)
                    peer.direct = {};
            }
            g.mapped_until = 0;
        }
        if (change.announce || ipv6 != g.ipv6)
            RefreshDiscovery();
        g.ipv6 = ipv6;
        g.checks_enabled = !loopback;
        g.route = route;
        if (change.wake_mapping)
            g.mapping_changed.notify_all();
        if (g.mapped_until > LeaseMs())
            mapped_port = g.mapped_port;
    }
    // Report the same endpoint as Stamp, including a live router lease. Keep
    // formatting and log I/O outside the lock, using this round's snapshot.
    COOP_NOTE(LOG_INFO,
              "STUN: {} of {} servers answered: on the internet we are {}:{}{}{}{}; on the home "
              "network {}:{}{}{}",
              answered, servers.size(), route.pub.empty() ? "?" : route.pub.c_str(),
              mapped_port ? mapped_port : route.pub_port,
              !answered && !route.pub.empty() ? " (cached IP)" : "",
              mapped_port ? " (mapped port)" : "",
              route.strict ? " (strict router, direct connections may fail)" : "",
              route.lan.empty() ? "?" : route.lan.c_str(), route.lan_port,
              !have_lan && !route.lan.empty() ? " (cached IP)" : "",
              loopback ? " (the game's port is this PC only: a test)" : "");
    if (different_ips)
        COOP_NOTE(LOG_INFO, "STUN servers saw different public IPv4 addresses");
    if (!ipv6.empty())
        COOP_NOTE(LOG_INFO, "native IPv6 candidate available");
    return answered != 0 && !route.lan.empty();
}

// Prefer LAN on a shared public IP until a signed probe proves another path.
std::pair<std::string, u16> Reach(const Peer& p, unsigned attempt = 0) {
    if (const auto& route = p.direct.route)
        return {Dotted(route->logical.ip), ntohs(route->logical.port)};
    const auto now = LeaseMs();
    if (p.lan.empty() && (p.pub.empty() || g.route.pub.empty() || p.pub == g.route.pub) &&
        !g.ipv6.empty() && p.ipv6.port)
        return {Dotted(Net::Direct::VirtualAddress(p.sender)), ntohs(p.ipv6.port)};
    if (p.pub.empty() || g.route.pub.empty())
        return {p.lan, p.lan_port};
    if (p.pub == g.route.pub) {
        if (p.route.SharedWan(now) && attempt % 4 != 3)
            return {p.pub, p.route.Current(now)};
        return {p.lan, p.lan_port};
    }
    return {p.pub, p.route.Destination(now, p.pub_port, attempt)};
}

std::pair<std::string, u16> OurAddress() {
    Net::EnsureP2PTransport();
    std::lock_guard lock(g.mutex);
    if (g.route.lan.empty()) {
        return {"127.0.0.1", Net::GetP2PConfiguredPort()};
    }
    return {g.route.lan, g.route.lan_port};
}

// ---- opening our router to a friend's game ------------------------------------------------------
// The user's two-PC test (2026-12-13): a Mac's summon reached this PC over the relays, but the
// Mac's game's activation, sent straight to this PC's internet address, never arrived: a home
// router lets in only what answers something sent out first, and a guest's game sends nothing
// before that activation. Send from the game port. A verified incoming probe can
// reveal a different port on the public IP that this peer announced.
// Send immediately, then retry at these offsets. Keep the first two seconds of a
// summon dense and back off through the same 9.5 s window. Signaling retries separately.
constexpr int DiscoveryRetriesMs[] = {300, 600};
constexpr int SummonRetriesMs[] = {500, 1000, 1500, 2000, 3500, 5000, 6500, 8000, 9500};
constexpr s64 PunchIntervalMs = 10'000;

struct ProbeTarget {
    u32 addr{};
    u16 port{};
    u32 generation{};
    Probe::Packet packet{};
    u32 size{};

    void Send() const {
        if (size && generation == g_keys_gen.load(std::memory_order_relaxed) &&
            !Net::P2PIsLoopbackOnly()) {
            Net::P2PSendRaw(packet.data(), size, addr, port);
        }
    }
};

// Caller holds g.mutex. The target must still belong to the exact bell we
// claimed (host), or the exact claim we accepted (guest).
bool HasCurrentBell(const Peer& p, s64 now) {
    // The game can withdraw the sign as it joins. Keep the same peer eligible
    // during that handoff only while the corresponding room still knows them.
    if (p.back.bell.empty() || now >= p.back.until)
        return false;
    if (p.back.sign_key.empty()) {
        if (!g.my_bell.empty())
            return !g.my_claim.empty() && p.back.Live(g.my_bell, now);
        if (g.joined_room && g.host_from == p.sender)
            return true;
        const auto room = g.rooms.find(g.pending_room);
        return g.pending_join && room != g.rooms.end() && room->second.sender == p.sender;
    }
    const auto it = g.signs.find(p.back.sign_key);
    if (it != g.signs.end())
        return it->second.claimed && it->second.from == p.sender &&
               p.back.Live(it->second.bell, now);
    const auto seat = g.seats.find(p.sender);
    return g.hosting && seat != g.seats.end() && seat->second.id;
}

// All check state belongs to a single peer and bell, under g.mutex. The
// receive thread uses try_lock and the existing retry schedule absorbs loss.
bool CanCheck(const Peer& p, s64 now) {
    return g.login && g.checks_enabled && p.supports_checks &&
           HasCurrentBell(p, now) && UnixMs() - p.seen_ms <= 120'000;
}

void SendCheck(const Peer& p, Check::Endpoint target, const Check::Nonce& nonce, bool response) {
    Check::Packet bytes;
    if (Check::Encode(bytes, PeerKeys(p).key, g.me, p.sender, p.back.bell, nonce, response))
        Net::Direct::Send(target, bytes.data(), bytes.size());
}

void Challenge(Peer& p, Check::Endpoint target, s64 now) {
    auto& pending = target.IsV6() ? p.direct.v6 : p.direct.v4;
    if ((!p.direct.route || p.direct.FollowingHost(!p.back.sign_key.empty(), target)) &&
        pending.Start(target, now))
        SendCheck(p, target, pending.nonce, false);
}

bool PublicSource(Check::Endpoint source) {
    Net::Router::Ip ip{};
    std::memcpy(ip.data(), &source.ip, ip.size());
    return ntohs(source.port) >= 1024 && Net::Router::PublicCandidate(ip);
}

Probe::Result TryAlternate(Peer& p, Check::Endpoint source, const Probe::Packet& packet, s64 now) {
    if (!CanCheck(p, now))
        return Probe::Result::Unknown; // no matching address or eligible alternate peer
    if (p.pub.empty() || p.pub == g.route.pub || !p.pub_port ||
        p.direct.route || !PublicSource(source) || Dotted(source.ip) == g.route.pub)
        return Probe::Result::Ineligible;
    // Authenticate without touching the current route or its replay window.
    auto candidate = p.route;
    candidate.last_seq = std::max(candidate.last_seq, p.direct.alternate_seq);
    const auto result =
        candidate.Inspect(packet, PeerKeys(p).key, p.sender, g.me, ntohs(source.port), now);
    if (result != Probe::Result::Accepted)
        return result;
    p.direct.alternate_seq = candidate.last_seq;
    ++p.other_ip;
    Net::Trace::Note("alternate IPv4 probe matched");
    if (!p.back.contacted && (p.back.sign_key.empty() || p.direct.unanswered))
        Challenge(p, source, now);
    return Probe::Result::Accepted;
}

void OnCheck(Check::Endpoint source, const u8* bytes, size_t size) {
    std::unique_lock lock(g.mutex, std::try_to_lock);
    if (!lock) {
        ++g.mutex.missed_check;
        Net::Trace::Note("route check lock busy");
        return;
    }
    const auto now = LeaseMs();
    bool eligible = false;
    bool candidate = false;
    for (auto& [name, p] : g.peers) {
        if (!CanCheck(p, now))
            continue;
        eligible = true;
        // IPv6 is an explicit encrypted advertisement. IPv4 may be learned
        // from a signed probe, but its challenge must return from that tuple.
        if (source.IsV6() ? (!p.ipv6.port || source != p.ipv6 || g.ipv6.empty())
                          : !PublicSource(source))
            continue;
        candidate = true;
        Check::Message msg;
        if (!msg.Decode({bytes, size}, PeerKeys(p).key, p.sender, g.me, p.back.bell))
            continue;
        ++p.verified_checks;
        // Once a host has received a native answer, a delayed check must
        // never migrate a working IPv4 connection. A guest may have heard
        // the host even while all of its own answers are still being lost.
        const bool host = !p.back.sign_key.empty();
        if (host && !p.direct.route && (p.back.contacted || (source.IsV6() && !p.direct.unanswered))) {
            Net::Trace::Note(p.back.contacted ? "direct contact already made" : "fallback not due");
            return;
        }
        if (!msg.response) {
            if (p.direct.CanAnswer(host, source) && now >= p.direct.next_reply) {
                p.direct.next_reply = now + 150;
                SendCheck(p, source, msg.nonce, true);
                // Both ends must learn a v6 route. A lost response can be
                // recovered even after one end has already selected it.
                if (source.IsV6())
                    Challenge(p, source, now);
            } else {
                Net::Trace::Note(p.direct.CanAnswer(host, source) ? "reply rate limited" :
                                                                      "route choice pending or pinned");
            }
            return;
        }
        auto& pending = source.IsV6() ? p.direct.v6 : p.direct.v4;
        if (p.direct.route && !p.direct.FollowingHost(host, source)) {
            Net::Trace::Note("route already pinned");
            return;
        }
        if (!pending.Consume(msg, source, now)) {
            Net::Trace::Note("no matching live challenge");
            return;
        }
        const auto [ip, port] = Reach(p);
        in_addr addr{};
        if (!port || inet_pton(AF_INET, ip.c_str(), &addr) != 1 || !addr.s_addr) {
            Net::Trace::Note("no logical route");
            return;
        }
        if (auto binding = Net::Direct::Install({addr.s_addr, htons(port)}, source, p.direct.route)) {
            p.direct.route = std::move(binding);
            Net::Trace::Note(source.IsV6() ? "IPv6 confirmed" : "alternate IPv4 confirmed");
            g_worker.Post(std::chrono::milliseconds(0), [name, six = source.IsV6(), bell = p.back.bell] {
                COOP_NOTE(LOG_INFO, "confirmed direct {} route for {} (attempt {:016x})",
                          six ? "IPv6" : "alternate IPv4", name, Probe::AttemptId(bell));
            });
        } else {
            Net::Trace::Note("route install refused");
        }
        return;
    }
    Net::Trace::Note(candidate ? "route authentication failed" :
                     eligible ? "route source mismatch" : "no eligible route check");
}

// Caller holds g.mutex. Never resolve a hostname supplied through a relay.
ProbeTarget PrepareProbe(const Peer& p, unsigned attempt = 0, bool summon = false) {
    auto [addr, port] = Reach(p, attempt);
    // Reuse a few scheduled summon probes. Discovery and idle LAN traffic
    // never test the public address. Don't send game packets there on spec.
    const bool shared = !g.route.pub.empty() && p.pub == g.route.pub;
    if (shared && summon && attempt >= 2 && attempt % 2 == 0 &&
        !p.back.contacted && p.pub_port >= 1024) {
        const auto now = LeaseMs();
        Net::Router::Ip ip{};
        if (now >= p.route.lan_until && HasCurrentBell(p, now) &&
            inet_pton(AF_INET, p.pub.c_str(), ip.data()) == 1 && Net::Router::PublicCandidate(ip)) {
            addr = p.pub;
            port = p.route.Destination(now, p.pub_port, attempt);
        }
    }
    in_addr to{};
    if (!port || addr == "127.0.0.1" || inet_pton(AF_INET, addr.c_str(), &to) != 1 ||
        !to.s_addr || Net::Direct::Virtual(to.s_addr)) {
        return {};
    }
    static u64 seq = 0; // protected by g.mutex, across room changes
    ProbeTarget target{to.s_addr, htons(port), g_keys_gen.load(std::memory_order_relaxed)};
    if (!g.route.pub.empty() && (shared || addr == p.pub) &&
        Probe::Encode(target.packet, PeerKeys(p).key, g.me, p.sender, ++seq)) {
        target.size = static_cast<u32>(target.packet.size());
    } else {
        target.packet = {0, 1, 0, 0, 0x21, 0x12, 0xa4, 0x42};
        RAND_bytes(target.packet.data() + 8, 12);
        target.size = 20;
    }
    return target;
}

// Recheck on retries so a newly learned port takes effect during the same summon.
enum class ProbeBurst { Discovery, Summon };

void PunchTo(const std::string& name, Peer& p, ProbeBurst burst,
             const std::string& summon_bell = {}) {
    const std::span<const int> retries_ms = burst == ProbeBurst::Summon
        ? std::span<const int>(SummonRetriesMs) : std::span<const int>(DiscoveryRetriesMs);
    const auto first = PrepareProbe(p);
    if (!first.size && (burst != ProbeBurst::Summon ||
                        (!p.ipv6.port && (g.route.pub.empty() || p.pub != g.route.pub))))
        return;
    u64 schedule = 0;
    if (burst == ProbeBurst::Summon) {
        static u64 serial = 0; // g.mutex protects all callers, including discovery.
        schedule = ++serial;
        if (!p.back.StartProbes(summon_bell, LeaseMs(), retries_ms.back(), schedule))
            return;
    }
    first.Send();
    if (first.size && burst == ProbeBurst::Summon) {
        const char* route = Dotted(first.addr) == p.lan ? "LAN"
                            : p.route.Current(LeaseMs()) ? "verified inbound probe"
                                                         : "advertised port, no fresh verified probe";
        COOP_NOTE(LOG_INFO, "summon UDP destination for {} is {}:{} ({}, attempt {:016x})",
                  name, Dotted(first.addr), ntohs(first.port), route, Probe::AttemptId(summon_bell));
    }
    const auto generation = g_keys_gen.load(std::memory_order_relaxed);
    // A slow claim may not have reached the guest during the initial
    // burst. Retry checks only, with the same bell and original deadline.
    constexpr int late_checks[] = {12'000, 16'000, 20'000, 24'000, 28'000};
    const bool late = burst == ProbeBurst::Summon && p.supports_checks &&
                      p.ipv6.port && !g.ipv6.empty();
    const auto count = retries_ms.size() + (late ? std::size(late_checks) : 0);
    for (unsigned attempt = 1; attempt <= count; ++attempt) {
        const bool probe = attempt <= retries_ms.size();
        const int delay_ms = probe ? retries_ms[attempt - 1]
                                   : late_checks[attempt - 1 - retries_ms.size()];
        g_worker.Post(std::chrono::milliseconds(delay_ms),
                      [name, sender = p.sender, generation, attempt, burst, probe, schedule] {
            ProbeTarget target;
            {
                std::lock_guard lock(g.mutex);
                const auto it = g.peers.find(name);
                if (generation != g_keys_gen.load(std::memory_order_relaxed) ||
                    it == g.peers.end() || it->second.sender != sender) {
                    return;
                }
                auto& peer = it->second;
                // Also reject timers from a previous arm of the same bell.
                if (burst == ProbeBurst::Summon &&
                    (peer.back.probe_burst != schedule ||
                     (!peer.back.bell.empty() && !HasCurrentBell(peer, LeaseMs()))))
                    return;
                if (probe)
                    target = PrepareProbe(peer, attempt, burst == ProbeBurst::Summon);
                if (burst == ProbeBurst::Summon && peer.ipv6.port && !g.ipv6.empty() &&
                    CanCheck(peer, LeaseMs())) {
                    const auto step = peer.direct.NextIPv6(!peer.back.sign_key.empty(),
                                                           peer.back.contacted, attempt);
                    if (step == Check::IPv6Step::Challenge) {
                        Challenge(peer, peer.ipv6, LeaseMs());
                    } else if (step == Check::IPv6Step::Prime) {
                        // An ordinary Binding request cannot authorize a route.
                        std::array<u8, 20> prime{0, 1, 0, 0, 0x21, 0x12, 0xa4, 0x42};
                        if (RAND_bytes(prime.data() + 8, 12) == 1)
                            Net::Direct::Send(peer.ipv6, prime.data(), prime.size());
                    }
                }
            }
            target.Send();
        });
    }
}

// ---- Chalice Dungeons by glyph -------------------------------------------------------------------
// (the user, 2026-12-10: "the custom chalice dungeons where you input a code and it needs online
// to work"). The game uploads a dungeon it made (ChannelUploadRequest: the layout as FormData and
// its chalice) and shows the glyph the server gives back (DiscernmentWord); another player types
// the glyph (ChannelWordSearchRequest) and gets the layout back to build the same dungeon. Here
// the glyph comes from the layout itself (the same dungeon has the same glyph for everyone), the
// dungeons go to friends over the relays in pieces, are kept on disk, and a glyph not known yet is
// asked for: whoever has it answers. The message names and fields were learned from the Lantern
// project's notes and code (GPL-3; nothing of it is copied here).
struct Dungeon {
    u64 id{};
    std::string word;    // 8 characters for shared dungeons, 4 for built-in story glyphs
    json fields;         // HolyGrailTypeId, RitualLevel, FixedOrGeneral, SubFeatureFlag, WishMaterialList
    std::string form;    // the layout (base64, as the game sent it); empty: a story dungeon
    u32 user{};          // who made it (the game's UserId)
    std::string owner;   // ... their online name
    s64 made_ms{};
    s64 share{1};
};
struct DungeonPieces {
    std::vector<std::string> parts;
    size_t have{};
    json head;
    Clock::time_point last_piece{};
};
std::condition_variable g_dungeon_ready;
std::mutex g_dungeon_mutex;
std::map<u64, Dungeon> g_dungeons;                // by ChannelId
std::map<std::string, DungeonPieces> g_pieces;    // by sender + id, while they arrive
bool g_dungeons_loaded{false};
constexpr size_t MostDungeons = 200;
constexpr size_t DungeonPiece = 1800; // characters of FormData a relay message carries (ntfy: 4 KB)
constexpr size_t MaxDungeonBytes = 1024 * 1024;
constexpr size_t MqttDungeonPiece = 24 * 1024;
constexpr s64 NoChannel = 0x1040a;    // the game's "no such dungeon"

// Local and shared dungeons use odd IDs. Reserve a distinct even range for
// community slots so a cache miss never tells the game to remove one.
constexpr u64 CommunityTag = 0x4c2ull << 40;
constexpr u64 CommunityMask = (1ull << 40) - 2;
u64 CommunityId(std::string_view word) {
    return CommunityTag | (Fnv64(word) & CommunityMask);
}

bool CommunityChannel(u64 id) {
    return (id & ~CommunityMask) == CommunityTag;
}

std::filesystem::path DungeonFile() {
    return Common::FS::GetUserPath(Common::FS::PathType::UserDir) / "friends_dungeons.json";
}

// The glyph alphabet the game shows (no l, o, 0 or 1).
std::string GlyphOf(std::string_view key) {
    static constexpr char Alphabet[] = "abcdefghijkmnpqrstuvwxyz23456789";
    u64 h = Fnv64(std::string("glyph/") + std::string(key));
    std::string w;
    for (int i = 0; i < 8; ++i) {
        w += Alphabet[h % 32];
        h = (h >> 5) ^ (h * 0x9E3779B97F4A7C15ull);
    }
    return w;
}

std::string Lower(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return s;
}

json DungeonJson(const Dungeon& d) {
    return json{{"id", d.id},       {"word", d.word},         {"fields", d.fields}, {"form", d.form},
                {"user", d.user},   {"owner", d.owner},       {"made", d.made_ms},  {"share", d.share}};
}

// (the caller holds g_dungeon_mutex)
void LoadDungeonsLocked() {
    if (g_dungeons_loaded) {
        return;
    }
    g_dungeons_loaded = true;
    std::ifstream in{DungeonFile(), std::ios::binary};
    const json all = json::parse(in, nullptr, false);
    if (!all.is_array()) {
        return;
    }
    for (const auto& e : all) {
        Dungeon d;
        d.id = e.value("id", 0ull);
        d.word = e.value("word", "");
        d.fields = e.value("fields", json::object());
        d.form = e.value("form", "");
        d.user = e.value("user", 0u);
        d.owner = e.value("owner", "");
        d.made_ms = e.value("made", 0ll);
        d.share = e.value("share", 1ll);
        if (d.id != 0 && !CommunityChannel(d.id) && d.word.size() == 8) {
            g_dungeons[d.id] = std::move(d);
        }
    }
}

void SaveDungeonsLocked() {
    json all = json::array();
    for (const auto& [id, d] : g_dungeons) {
        if (!d.form.empty()) { // (story dungeons are made again on asking)
            all.push_back(DungeonJson(d));
        }
    }
    const auto path = DungeonFile();
    const auto tmp = std::filesystem::path(path).concat(".tmp");
    {
        std::ofstream out{tmp, std::ios::binary | std::ios::trunc};
        out << all.dump();
        if (!out) {
            return;
        }
    }
    std::error_code ec;
    std::filesystem::rename(tmp, path, ec);
}

// Keeps `d` (the newest first out when there are too many); returns the kept one.
Dungeon& KeepDungeonLocked(Dungeon d) {
    LoadDungeonsLocked();
    if (const auto it = g_dungeons.find(d.id); it != g_dungeons.end()) {
        if (it->second.form.empty() && !d.form.empty()) {
            it->second.form = d.form;
        }
        return it->second;
    }
    while (g_dungeons.size() >= MostDungeons) {
        auto oldest = g_dungeons.begin();
        for (auto i = g_dungeons.begin(); i != g_dungeons.end(); ++i) {
            if (i->second.made_ms < oldest->second.made_ms) {
                oldest = i;
            }
        }
        g_dungeons.erase(oldest);
    }
    return g_dungeons.emplace(d.id, std::move(d)).first->second;
}

// Queue one piece at a time so a slow layout transfer cannot fill the worker's timer queue.
void SendDungeonPart(std::shared_ptr<const Dungeon> d, std::string sender, bool compact, size_t i) {
    const size_t piece = compact ? MqttDungeonPiece : DungeonPiece;
    const size_t parts = (d->form.size() + piece - 1) / piece;
    json m = {{"kind", compact ? "dungeon_reply" : "dungeon"}, {"name", sender},
              {"maker", d->owner}, {"id", d->id}, {"part", i}, {"parts", parts},
              {"data", d->form.substr(i * piece, piece)}};
    if (i == 0) {
        m["word"] = d->word;
        m["fields"] = d->fields;
        m["user"] = d->user;
        m["made"] = d->made_ms;
    }
    Publish(std::move(m), compact);
    if (i + 1 < parts) {
        g_worker.Post(std::chrono::milliseconds(compact ? 60 : 150),
                      [d = std::move(d), sender = std::move(sender), compact, i] {
            SendDungeonPart(d, sender, compact, i + 1);
        });
    }
}

void SendDungeon(Dungeon d, bool compact = false) {
    std::string sender;
    {
        std::lock_guard lock(g.mutex);
        sender = g.name;
    }
    g_worker.Post(std::chrono::milliseconds(0),
                  [d = std::make_shared<const Dungeon>(std::move(d)), sender = std::move(sender), compact] {
        SendDungeonPart(d, sender, compact, 0);
    });
}

// From the relays, after deduplication: a dungeon's piece, or someone asking for a glyph.
void OnDungeonMessage(const std::string& kind, const json& m, const std::string& from, s64 now) {
    if (kind == "dungeon_ask") {
        const std::string word = Lower(m.value("word", ""));
        std::optional<Dungeon> have;
        {
            std::lock_guard lock(g_dungeon_mutex);
            LoadDungeonsLocked();
            for (const auto& [id, d] : g_dungeons) {
                if (d.word == word && !d.form.empty()) {
                    have = d;
                    break;
                }
            }
        }
        if (have) {
            LOG_INFO(Lib_NpMatching2, "friends: {} asks for glyph {}: sending the dungeon", m.value("name", "?"), word);
            const bool compact = m.value("compact", false) && MqttConnected();
            SendDungeon(std::move(*have), compact);
        }
        return;
    }
    const u64 id = m.value("id", 0ull);
    const size_t parts = m.value("parts", 0u);
    const size_t part = m.value("part", 0u);
    const bool compact = kind == "dungeon_reply";
    const size_t piece = compact ? MqttDungeonPiece : DungeonPiece;
    if (id == 0 || CommunityChannel(id) || parts == 0 ||
        parts > (MaxDungeonBytes + piece - 1) / piece || part >= parts) {
        return;
    }
    std::lock_guard lock(g_dungeon_mutex);
    LoadDungeonsLocked();
    if (const auto it = g_dungeons.find(id); it != g_dungeons.end() && !it->second.form.empty()) {
        return; // (known already)
    }
    const auto received = Clock::now();
    std::erase_if(g_pieces, [received](const auto& p) {
        return received - p.second.last_piece > std::chrono::minutes(2);
    });
    const auto data = m.find("data");
    if (data == m.end() || !data->is_string()) {
        return;
    }
    const auto& bytes = data->get_ref<const std::string&>();
    if (bytes.empty() || bytes.size() > std::min(piece, MaxDungeonBytes - part * piece) ||
        (part + 1 < parts && bytes.size() != piece)) {
        return;
    }
    const auto transfer = from + (compact ? "/reply/" : "/") + std::to_string(id);
    if (g_pieces.size() >= 16 && !g_pieces.contains(transfer)) {
        return;
    }
    DungeonPieces& p = g_pieces[transfer];
    if (p.parts.size() != parts) {
        p = {};
        p.parts.resize(parts);
    }
    if (part == 0) {
        p.head = m;
    }
    if (p.parts[part].empty()) {
        p.last_piece = received;
        p.parts[part] = bytes;
        ++p.have;
    }
    const bool whole = !p.head.is_null() && p.have == parts;
    if (!whole) {
        return;
    }
    Dungeon d;
    d.id = id;
    d.word = Lower(p.head.value("word", ""));
    d.fields = p.head.value("fields", json::object());
    d.user = p.head.value("user", 0u);
    d.owner = p.head.value("maker", "");
    d.made_ms = p.head.value("made", now);
    d.form.reserve((parts - 1) * piece + p.parts.back().size());
    for (const auto& s : p.parts) {
        d.form += s;
    }
    g_pieces.erase(transfer);
    if (d.word.size() != 8 || d.form.empty()) {
        return;
    }
    LOG_INFO(Lib_NpMatching2, "friends: dungeon {} made by {} ({} bytes of layout)", d.word, d.owner, d.form.size());
    KeepDungeonLocked(std::move(d));
    g_dungeon_ready.notify_all();
    SaveDungeonsLocked();
}

// ---- messages in ----------------------------------------------------------------------------------
void RaiseMemberEvent(ShadNet::ShadNetClient* client, u32 ctx, u64 room, u32 event,
                      const shadnet::MatchingRoomMemberData& m, u32 cause);
void LoseHostedRoom(u64 room, u32 cause);

bool PublicGuestAddress(const std::string& address) {
    Net::Router::Ip ip{};
    return address.size() <= 15 && address.find('\0') == std::string::npos &&
           inet_pton(AF_INET, address.c_str(), ip.data()) == 1 && Net::Router::PublicCandidate(ip);
}

bool GuestLanEndpoint(const std::string& address, u32 port) {
    Net::Router::Ip ip{};
    return port >= 1024 && port <= 65535 && address.size() <= 15 &&
           address.find('\0') == std::string::npos &&
           inet_pton(AF_INET, address.c_str(), ip.data()) == 1 &&
           (Net::Router::Private(ip) || (address == "127.0.0.1" && g.route.lan == address));
}

bool GuestOnLan(const shadnet::MatchingRoomMemberData& member) {
    return GuestLanEndpoint(member.addr(), member.port());
}

// All lookups and uses of the returned peer are under g.mutex.
Peer* FindPeer(const std::string& name) {
    const auto it = g.peers.find(name);
    return it == g.peers.end() ? nullptr : &it->second;
}

// Refresh only the published roster. The host's own connection may be using
// a different, peer-specific NAT mapping, which stays pinned.
void RefreshGuestRoute(const std::string& name, const Peer& peer) {
    const auto seat = g.seats.find(peer.sender);
    if (seat == g.seats.end() || !seat->second.id || peer.pub_port < 1024 ||
        !PublicGuestAddress(peer.pub))
        return;
    for (auto& m : *g.room.mutable_members()) {
        if (m.member_id() != seat->second.id || m.npid() != name)
            continue;
        if (!GuestOnLan(m)) {
            m.set_addr(peer.pub);
            m.set_port(peer.pub_port);
        } else if (GuestLanEndpoint(peer.lan, peer.lan_port)) {
            m.set_addr(peer.lan);
            m.set_port(peer.lan_port);
        }
        // For a LAN member, AddGuestRoutes publishes the changed WAN alternative.
        ++g.hosted_revision;
        g.room_changed = true;
        return;
    }
}

// Optional on the existing admission messages. Older builds omit the field.
bool SupportsWalls(const json& msg) {
    const auto it = msg.find("walls_v1");
    return it != msg.end() && it->is_boolean() && it->get<bool>();
}

void AddGuestRoutes(json& msg) {
    if (g.hosting && g.room.room_data().room_id() &&
        VR::Coop::Walls::room.load() == g.room.room_data().room_id())
        msg["walls_v1"] = true;
    // Two-player rooms already know the host and guest from their handshake.
    // Never include departed seats or their tickets.
    if (g.room.members_size() < 3)
        return;
    for (const auto& [sender, seat] : g.seats) {
        if (!seat.id || sender.size() != 16)
            continue;
        const auto slot = std::to_string(seat.id);
        msg["owners"][slot] = sender;
        // Forward only advertised alternatives, never a NAT port learned
        // specifically for traffic between the host and this guest.
        const auto& members = g.room.members();
        const auto guest = std::find_if(members.begin(), members.end(), [&](const auto& member) {
            return member.member_id() == seat.id;
        });
        if (guest == members.end())
            continue;
        const auto* peer = FindPeer(guest->npid());
        if (!peer || peer->sender != sender || !PublicGuestAddress(peer->pub))
            continue;
        const auto& p = *peer;
        if (GuestOnLan(*guest) && p.pub_port >= 1024) {
            msg["guest_wan"][slot] = {p.pub, p.pub_port};
        } else if (guest->addr() == p.pub && GuestLanEndpoint(p.lan, p.lan_port)) {
            // Two guests can share a router even when the host lives elsewhere.
            // Only include a private alternative if another live seat needs it.
            for (const auto& other : members) {
                if (other.member_id() <= 1 || other.member_id() == seat.id)
                    continue;
                const auto* partner = FindPeer(other.npid());
                if (partner && partner->pub == p.pub && LivePeer(*partner)) {
                    msg["guest_lan"][slot] = {p.lan, p.lan_port};
                    break;
                }
            }
        }
    }
}

GuestOwners ReadGuestRoutes(const json& msg, const shadnet::CreateJoinRoomResponse& details) {
    GuestOwners owners;
    const auto field = msg.find("owners");
    if (field == msg.end() || !field->is_object() || details.members_size() > 32)
        return owners; // Older hosts send only the original roster.
    for (const auto& member : details.members()) {
        if (member.member_id() < 2 || member.member_id() > 32 || member.npid() == g.name ||
            member.npid().empty() || member.npid().size() > 16)
            continue;
        const auto slot = std::to_string(member.member_id());
        const auto it = field->find(slot);
        if (it == field->end() || !it->is_string())
            continue;
        const auto& sender = it->get_ref<const std::string&>();
        if (sender.size() != 16 || sender.find_first_not_of("0123456789abcdef") != std::string::npos)
            continue;
        const auto [owner, inserted] = owners.try_emplace(member.npid(), GuestOwner{sender, {}});
        // Save both options even if our own STUN reply hasn't arrived yet.
        const bool local = GuestOnLan(member);
        const auto routes = msg.find(local ? "guest_wan" : "guest_lan");
        if (!inserted || routes == msg.end() || !routes->is_object())
            continue;
        const auto route = routes->find(slot);
        if (route == routes->end() || !route->is_array() || route->size() != 2 ||
            !(*route)[0].is_string() || !(*route)[1].is_number_unsigned())
            continue;
        const auto& address = (*route)[0].get_ref<const std::string&>();
        const auto port = (*route)[1].get<u64>();
        if (port < 1024 || port > 65535)
            continue;
        const bool valid = local ? PublicGuestAddress(address)
                                 : PublicGuestAddress(member.addr()) &&
                                       GuestLanEndpoint(address, static_cast<u16>(port));
        if (!valid)
            continue;
        owner->second.alternate = address;
        owner->second.port = static_cast<u16>(port);
        owner->second.lan = !local;
    }
    return owners;
}

// Pending connections can still be using the preceding public port. A
// revision for an unrelated seat must not overwrite that retry destination.
void RememberReplacedRoutes(const RemoteRoom& before, const shadnet::CreateJoinRoomResponse& after,
                            const GuestOwners& owners) {
    if (owners.empty() || before.owners.empty())
        return;
    for (const auto& old : before.details.members()) {
        const auto slot = old.member_id();
        if (slot < 2 || slot >= g.joined_members.size())
            continue;
        auto& seat = g.joined_members[slot];
        if (old.npid() != seat.name || old.join_date() != seat.joined_at)
            continue;
        const auto prior = before.owners.find(seat.name);
        const auto next = owners.find(seat.name);
        if (prior == before.owners.end() || next == owners.end() ||
            prior->second.sender != next->second.sender)
            continue;
        const auto& members = after.members();
        const auto match = std::find_if(members.begin(), members.end(), [&](const auto& m) {
            return m.member_id() == slot && m.npid() == seat.name && m.join_date() == seat.joined_at;
        });
        if (match == members.end())
            continue;
        const bool local = GuestOnLan(old);
        const auto& ip = local ? prior->second.alternate : old.addr();
        const auto port = local ? prior->second.port : old.port();
        const bool new_local = GuestOnLan(*match);
        const auto& new_ip = new_local ? next->second.alternate : match->addr();
        const auto new_port = new_local ? next->second.port : match->port();
        // A first public address or a late LAN alternative also warrants
        // another proof window, even when there is no old port to retain.
        const bool changed_wan = new_port != port || new_ip != ip;
        if (changed_wan || old.addr() != match->addr() || old.port() != match->port() ||
            prior->second.alternate != next->second.alternate || prior->second.port != next->second.port)
            guest_route_revision.fetch_add(1, std::memory_order_relaxed);
        in_addr previous{};
        if (changed_wan && PublicGuestAddress(ip) &&
            port >= 1024 && port <= 65535 && inet_pton(AF_INET, ip.c_str(), &previous) == 1) {
            seat.previous_addr_nbo = previous.s_addr;
            seat.previous_port_nbo = htons(static_cast<u16>(port));
            seat.replacement_port_nbo = 0;
        }
    }
}

// Before deriving any native addresses, evict a cached namesake. The
// confirmed host endpoint then supplies the fallback until the real peer
// announces itself. Matching peers retain their learned ports and probes.
void BindGuestOwners(const GuestOwners& owners) {
    g.joined_owners = owners;
    for (const auto& [name, owner] : owners) {
        const auto peer = g.peers.find(name);
        if (peer != g.peers.end() && peer->second.sender != owner.sender)
            RemovePeer(name);
    }
}

// Borrowed from the room under g.mutex.
struct GuestEndpoint {
    const std::string& address;
    u32 port;

    bool Matches(const std::string& ip, u16 port_nbo) const {
        return port == ntohs(port_nbo) && address == ip;
    }
};

struct GuestRoutes {
    GuestEndpoint selected;
    std::optional<GuestEndpoint> other{};
    bool probe_shared{};
    bool confirmed{};
    bool verified_lan{};
    const GuestMembership* seat{};
    u16 advertised_port{};

    bool HasReplacement() const {
        return confirmed && seat && seat->previous_port_nbo && advertised_port &&
               advertised_port != selected.port;
    }

    bool VerifiedReplacement() const {
        return HasReplacement() && seat->replacement_port_nbo == htons(advertised_port);
    }

    const GuestEndpoint* SharedLan() const {
        if (!other || selected.address == other->address)
            return nullptr;
        if (selected.address == g.route.pub)
            return &*other;
        return other->address == g.route.pub ? &selected : nullptr;
    }
};

// The host can put either endpoint first, depending on its own network.
// A shared public IP suggests LAN, but doesn't prove the guests can reach it.
GuestRoutes SelectGuestRoutes(const shadnet::MatchingRoomMemberData& member,
                              const GuestOwners& owners, const GuestMembership* seat = nullptr) {
    const GuestEndpoint original{member.addr(), member.port()};
    if (owners.empty() || g.route.pub.empty())
        return {original};
    const auto& name = member.npid();
    const auto it = owners.find(name);
    const auto bound = g.joined_owners.find(name);
    if (it == owners.end() || bound == g.joined_owners.end() ||
        bound->second.sender != it->second.sender)
        return {original};

    const auto& route = it->second;
    const GuestEndpoint alternate{route.alternate, route.port};
    const auto lan = route.lan ? alternate : original;
    const auto wan = route.lan || !route.port ? original : alternate;
    if (!PublicGuestAddress(wan.address) || wan.port < 1024 || wan.port > 65535)
        return {original};
    const bool paired = route.port && GuestLanEndpoint(lan.address, lan.port);
    const bool shared = paired && wan.address == g.route.pub;
    if (seat && seat->confirmed_port_nbo) {
        const auto ip = Dotted(seat->confirmed_addr_nbo);
        // A peer-specific NAT port is usable only after a round trip on that
        // exact endpoint, and only on this seat's advertised public address.
        if (ip == wan.address && ntohs(seat->confirmed_port_nbo) >= 1024) {
            const GuestEndpoint proven{wan.address, ntohs(seat->confirmed_port_nbo)};
            if (shared) {
                const bool verified = seat->verified_lan_port_nbo &&
                    lan.Matches(Dotted(seat->verified_lan_nbo), seat->verified_lan_port_nbo);
                return {proven, lan, false, true, verified};
            }
            return {proven, paired ? std::optional{lan} : std::nullopt, false, true};
        }
        if (shared && lan.Matches(ip, seat->confirmed_port_nbo))
            return {lan, wan, false, true};
    }
    if (!shared)
        return paired && !route.lan ? GuestRoutes{wan, lan} : GuestRoutes{original};
    return {lan, wan, true};
}

bool RemoteAddress(const std::string& address, u32 port) {
    return !g.route.pub.empty() && address != g.route.pub && port >= 1024 && port <= 65535 &&
           PublicGuestAddress(address);
}

void SetGuestEndpoint(shadnet::MatchingRoomMemberData& member) {
    const auto* peer = FindPeer(member.npid());
    if (!peer || peer->pub.empty()) {
        const auto routes = SelectGuestRoutes(member, g.joined_owners);
        if (routes.other) {
            if (routes.selected.address != member.addr()) {
                member.set_addr(routes.selected.address);
                member.set_port(routes.selected.port);
            }
            return;
        }
        // The host may already have the public address in the roster itself.
        if (!peer || (g.joined_owners.contains(member.npid()) &&
                      RemoteAddress(member.addr(), member.port())))
            return;
    }
    const auto [addr, port] = Reach(*peer);
    member.set_addr(addr);
    member.set_port(port);
}

// Called under the Friends mutex. A guest that was already playing needs a native
// member event to establish its gameplay link to a later guest. Compare only newer
// snapshots from the host that admitted us, after the game received its join reply.
void SyncGuestMembers(u64 room, const RemoteRoom& ad) {
    if (!g.joined_delivered || room != g.joined_room || ad.sender != g.host_from ||
        ad.owner != g.joined_host || ad.revision < g.joined_revision ||
        ad.details.members_size() > 32 || g.joined_member < 2 || g.joined_member > 32) {
        return;
    }
    std::array<const shadnet::MatchingRoomMemberData*, 33> members{};
    u32 listed = 0;
    for (const auto& m : ad.details.members()) {
        const auto id = m.member_id();
        if (!id || id >= members.size() || members[id] || m.npid().empty()) {
            return;
        }
        members[id] = &m;
        listed |= 1u << (id - 1);
    }
    if (!members[1] || members[1]->npid() != g.joined_host || ad.details.owner_member_id() != 1) {
        return;
    }
    const auto* self = members[g.joined_member];
    const auto seat = CheckGuestSeat(g.joined_revision, ad.revision, listed,
                                     ad.details.room_data().joined_slot_mask(), g.name,
                                     g.joined_members[g.joined_member].joined_at,
                                     self ? std::string_view(self->npid()) : std::string_view{},
                                     self ? self->join_date() : 0);
    if (seat == GuestSeat::Lost) {
        LoseHostedRoom(room, NpMatching2::ORBIS_NP_MATCHING2_EVENT_CAUSE_MEMBER_DISAPPEARED);
        return; // LoseHostedRoom also erased ad.
    }
    if (seat != GuestSeat::Renew) {
        return;
    }
    g.joined_seen_ms = LeaseMs();
    if (auto host = g.peers.find(ad.owner); host != g.peers.end() && host->second.sender == ad.sender)
        host->second.seen_ms = UnixMs();
    if (ad.revision == g.joined_revision) {
        return;
    }
    g.joined_revision = ad.revision;
    VR::Coop::Walls::Publish(room, ad.open_walls);
    BindGuestOwners(ad.owners);
    const auto notify = [room](u32 event, shadnet::MatchingRoomMemberData member) {
        PostForLogin(g.login, std::chrono::milliseconds(0),
                     [room, ticket = g.joined_ticket, ctx = g.ctx_id, event,
                      member = std::move(member)](auto& client) {
            {
                std::lock_guard lock(g.mutex);
                if (room != g.joined_room || ticket != g.joined_ticket) {
                    return;
                }
            }
            RaiseMemberEvent(&client, ctx, room, event, member, 0);
        });
    };
    for (u32 id = 2; id < members.size(); ++id) {
        const auto* next = members[id];
        auto& old = g.joined_members[id];
        // A leave and readmission can both happen between roster announcements.
        if (id == g.joined_member || (next ? old.name == next->npid() && old.joined_at == next->join_date()
                                          : old.name.empty())) {
            continue;
        }
        if (!old.name.empty()) {
#ifdef BBVR_UDP_RELAY
            Net::UdpRelay::game_routes.Invalidate(old.name);
#endif
            shadnet::MatchingRoomMemberData left;
            left.set_member_id(id);
            left.set_npid(old.name);
            left.set_join_date(old.joined_at);
            notify(NpMatching2::ORBIS_NP_MATCHING2_ROOM_EVENT_MEMBER_LEFT, std::move(left));
            old = {};
        }
        if (next) {
            PrioritizeDiscovery();
            auto peer = *next;
            SetGuestEndpoint(peer);
            old = {peer.npid(), peer.join_date()};
            notify(NpMatching2::ORBIS_NP_MATCHING2_ROOM_EVENT_MEMBER_JOINED, std::move(peer));
        }
    }
}

// Called with the room locked, after admission. Only the guest's view changes its own member ID.
json SeatReply(const std::string& to, u64 ticket, u32 id) {
    json ack{{"kind", "seat"}, {"room", g.room.room_data().room_id()}, {"name", g.name},
             {"to", to}, {"ticket", ticket}, {"full", id == 0}, {"revision", g.hosted_revision}};
    if (id) {
        AddGuestRoutes(ack);
        auto details = g.room;
        details.set_me_member_id(id);
        const auto bytes = details.SerializeAsString();
        ack["details"] = ToB64(reinterpret_cast<const u8*>(bytes.data()), bytes.size());
    }
    return ack;
}

void SendSeatReply(const std::string& to, u64 ticket, u32 id) {
    auto ack = SeatReply(to, ticket, id);
    const auto generation = g_keys_gen.load(std::memory_order_relaxed);
    g_worker.Post(std::chrono::milliseconds(0), [ack = std::move(ack), generation, to]() mutable {
        Publish(std::move(ack), false, generation, to);
    });
}

// The room mutex protects both the wire roster and its native member notifications.
void RemoveGuest(u32 member_id, u32 cause, const std::string& sender) {
    auto* members = g.room.mutable_members();
    const auto it = std::find_if(members->begin(), members->end(), [member_id](const auto& member) {
        return member.member_id() == member_id;
    });
    if (it == members->end() || member_id < 2 || member_id > 32) {
        return;
    }
#ifdef BBVR_UDP_RELAY
    Net::UdpRelay::game_routes.Invalidate(it->npid());
#endif
    if (auto peer = g.peers.find(it->npid()); peer != g.peers.end() && peer->second.sender == sender) {
        FinishSummon(peer->second, "guest left");
        peer->second.direct = {};
    }
    if (auto route = g.host_routes.extract(member_id)) {
        RememberRoute(sender, it->npid(), g.room.room_data().room_id(), route.mapped(), false, false);
        // Its old start timestamp must not shadow a legitimate namesake in
        // the new group after the original seat has actually been released.
        RemovePeer(it->npid());
        if (!PartyRoute(route.mapped().topic))
            g_worker.Post(std::chrono::milliseconds(0), RefreshSubscriptions);
    }
    auto member = *it;
    members->erase(it);
    ++g.hosted_revision;
    auto* rd = g.room.mutable_room_data();
    rd->set_joined_slot_mask(rd->joined_slot_mask() & ~(1u << (member_id - 1)));
    const bool open = g.wall_guests.Update(member_id, false, rd->joined_slot_mask());
    VR::Coop::Walls::Publish(rd->room_id(), open);
    rd->set_open_public_slots(rd->open_public_slots() + 1);
    g.room_changed = true;
    PostForLogin(g.login, std::chrono::milliseconds(40),
                 [ctx = g.ctx_id, room = rd->room_id(), member = std::move(member), cause](auto& client) {
        RaiseMemberEvent(&client, ctx, room, NpMatching2::ORBIS_NP_MATCHING2_ROOM_EVENT_MEMBER_LEFT,
                         member, cause);
    });
}

void ReleaseGuestRoute() {
#ifdef BBVR_UDP_RELAY
    Net::UdpRelay::game_routes.Invalidate();
#endif
    if (auto peer = g.peers.find(g.joined_host);
        peer != g.peers.end() && peer->second.sender == g.host_from) {
        FinishSummon(peer->second, "room left");
        peer->second.direct = {};
    }
    g.joined_owners.clear();
    if (g.guest_route) {
        RememberRoute(g.host_from, g.joined_host, g.joined_room, *g.guest_route, true, true);
        RemovePeer(g.joined_host);
        g.guest_route.reset();
        g_worker.Post(std::chrono::milliseconds(0), RefreshSubscriptions);
    }
}

void LoseHostedRoom(u64 room, u32 cause) {
    g.rooms.erase(room);
    if (!g.Switching() && g.pending_room == room) {
        g.pending_join = g.pending_room = 0;
        g.pending_route.reset();
        g.seat_reply.reset();
        g.seat_owners.clear();
    }
    if (g.joined_room != room) {
        return;
    }
    ReleaseGuestRoute();
    VR::Coop::Walls::Leave(g.joined_room);
    g.joined_room = g.joined_ticket = g.joined_member = 0;
    g.joined_host.clear();
    PostForLogin(g.login, std::chrono::milliseconds(0), [ctx = g.ctx_id, room, cause](auto& client) {
        RaiseMemberEvent(&client, ctx, room, NpMatching2::ORBIS_NP_MATCHING2_ROOM_EVENT_ROOM_DESTROYED,
                         {}, cause);
    });
}

void QueueWithdrawal(json msg, Keys keys);

// A rejoin can start while the healthy guest is still in this room. Restore
// the original party route for a departed guest even if the password changed.
void ListenForReturningGuests(u64 room) {
    bool wake = false;
    for (auto& [sender, peer] : g.recovery) {
        if (peer.room == room && !peer.listen && g.party.recent.contains(sender)) {
            peer.listen = true;
            wake = true;
        }
    }
    if (wake)
        g_worker.Post(std::chrono::milliseconds(0), RefreshSubscriptions);
}

void CloseHostedRoom() {
    if (!g.hosting) {
        return;
    }
#ifdef BBVR_UDP_RELAY
    Net::UdpRelay::game_routes.Invalidate();
#endif
    for (auto& [_, peer] : g.peers) {
        if (!peer.back.sign_key.empty()) {
            FinishSummon(peer, "room closed");
            peer.back = {};
            peer.direct = {};
        }
    }
    const auto room = g.room.room_data().room_id();
    // (The party a rejoin rings for: the guests of this room as it closes, the host's Dream trip
    // among the reasons, timed from now: a long session does not age them out, and a guest of an
    // earlier party is not one of them. code review 12-12.)
    // (Only guests who really joined this room: in it as it closes, or gone from it within the last
    // minute, the guest's own end of a Dream trip may come first. Not a seat refused for a full
    // room, nor one left long before: code review 12-12.)
    // (A room nobody joined, as a bell that found no one, keeps the party before it: a later rejoin
    // still looks for them. A room someone joined replaces it, empty when all left long ago.)
    if (!g.room_guests.empty()) {
        g.party.Remember(room, g.room_guests, UnixMs());
        for (const auto& [sender, seat] : g.seats) {
            const auto route = g.host_routes.find(seat.id);
            const auto guest = g.room_guests.find(sender);
            if (route != g.host_routes.end() && guest != g.room_guests.end()) {
                RememberRoute(sender, guest->second.name, room, route->second, false, true);
                RemovePeer(guest->second.name);
            }
        }
        ListenForReturningGuests(room);
        g.room_guests.clear();
    }
    VR::Coop::Walls::Leave(room);
    g.wall_guests = {};
    g.hosting = false;
    g.room.Clear();
    g.seats.clear();
    g.last_admission_ns = 0;
    // Capture every route before releasing it. A subsequent password edit must
    // neither discard the close nor forward it to another group.
    const json close{{"kind", "room_closed"}, {"room", room}, {"name", g.name}};
    QueueWithdrawal(close, g_keys_now);
    if (!g.host_routes.empty()) {
        for (const auto& route : HostRoutes())
            QueueWithdrawal(close, route);
        g.host_routes.clear();
        g_worker.Post(std::chrono::milliseconds(0), RefreshSubscriptions);
    }
}

// A restarted process may take its original online ID once the previous ticket has left
// or expired. Check this both when showing a sign and when acting on it.
bool EligibleGuest(const std::string& sender, const std::string& name, u64 origin, s64 now) {
    if (!g.party.Accepts(sender, name, origin, now)) {
        return false;
    }
    if (!origin) {
        return true;
    }
    for (const auto& [original, peer] : g.recovery) {
        if (peer.room == origin && peer.name == name && original != sender && LeaseMs() < peer.until)
            return false;
    }
    for (const auto& member : g.room.members()) {
        if (member.npid() == name) {
            const auto seat = g.seats.find(sender);
            return seat != g.seats.end() && seat->second.id == member.member_id();
        }
    }
    return true;
}

// Seamless notes in (the relay thread; sent three times under one trip number, so one copy is
// kept). Only the friend whose summon we took last is followed: friends sharing a password may
// play in more than one group, and their notes are not ours (code review 12-12).
std::mutex g_notes_mutex;
std::deque<std::pair<std::string, s64>> g_notes;
std::map<std::string, s64> g_notes_seen; // sender, trip, event and value -> when

void SeamlessNoteIn(const std::string& from, const std::string& host, u64 trip, const std::string& event,
                    s64 value, s64 now) {
    if (event.empty() || event.size() > 32) {
        return;
    }
    // ("drop" from any friend: a booted guest tells his host too; the receiver checks the room.)
    if (event != "drop" && (host.empty() || from != host)) {
        LOG_INFO(Lib_NpMatching2, "friends: a seamless note ({} {}) from a friend who is not our host: "
                                  "not ours", event, value);
        return;
    }
    std::lock_guard lock(g_notes_mutex);
    std::erase_if(g_notes_seen, [now](const auto& e) { return now - e.second > 60'000; });
    const std::string key = fmt::format("{}/{}/{}/{}", from, trip, event, value);
    if (!g_notes_seen.emplace(key, now).second || g_notes.size() >= 16) {
        return;
    }
    g_notes.emplace_back(event, value);
    LOG_INFO(Lib_NpMatching2, "friends: a seamless note from a friend: {} {}", event, value);
}

// The route to the first working STUN server can select a different adapter.
// Remember only the LAN candidate this bell started with, never an inbound alias.
void ArmSummon(Peer& p, const std::string& bell, const std::string& key) {
    PrioritizeDiscovery();
    in_addr initial{};
    if (p.pub.empty() || g.route.pub.empty())
        inet_pton(AF_INET, p.lan.c_str(), &initial);
    if (p.back.bell == bell || bell.empty() || bell.size() > 64)
        return;
    FinishSummon(p, "superseded");
    p.direct = {};
    p.back.Arm(bell, key, LeaseMs(), initial.s_addr);
    p.attempt = BeginWindow(bell, p);
    COOP_NOTE(LOG_INFO, "summon {:016x} {} armed", p.attempt->id, key.empty() ? "guest" : "host");
    auto sign = g.signs.find(key);
    if (key.empty()) {
        if (auto early = std::move(g.early))
            ReportWindow(*early, "before guest arm", nullptr, p.attempt.get());
    } else if (sign != g.signs.end() && sign->second.bell == bell) {
        if (auto early = std::move(sign->second.early))
            ReportWindow(*early, "before host arm", nullptr, p.attempt.get());
    }
    COOP_NOTE(LOG_INFO, "summon {:016x} options: reverse {}, route checks {}/{}, IPv6 {}/{}, "
              "shared public IP {}, strict router {}/{}, temporary mapping {}, prior verified port {}",
              p.attempt->id, p.supports_back, g.checks_enabled, p.supports_checks, !g.ipv6.empty(),
              p.ipv6.port != 0, !g.route.pub.empty() && g.route.pub == p.pub, g.route.strict,
              p.strict, g.mapping_enabled, p.route.Current(LeaseMs()) != 0);
    // Keep the timeline available even if the game exits before the timeout.
    for (const int seconds : {1, 3, 6, 9, 12, 16, 20, 24, 28, 31}) {
        g_worker.Post(std::chrono::seconds(seconds), [serial = p.attempt->serial, seconds] {
            std::unique_lock lock(g.mutex);
            for (auto& [_, peer] : g.peers) {
                if (!peer.attempt || peer.attempt->serial != serial)
                    continue;
                if (seconds == 31)
                    FinishSummon(peer, "final");
                else if (seconds == 12)
                    ReportWindow(*peer.attempt, "progress", &peer);
                else {
                    auto& window = *peer.attempt;
                    const auto id = window.id;
                    const auto start = window.trace.start;
                    const auto events =
                        Net::Trace::timeline.Read(window.trace, Net::Trace::timeline.Mark());
                    lock.unlock();
                    WriteTimeline(id, start, true, events);
                    return;
                }
                break;
            }
        });
    }
}

bool ActiveSummon(const Peer& p, s64 now, bool require_back = true) {
    if (!g.login || (require_back && !p.supports_back) || p.pub.empty() ||
        p.pub == g.route.pub || g.route.pub.empty() || !p.pub_port || p.sender.size() != 16)
        return false;
    Net::Router::Ip address{};
    if (inet_pton(AF_INET, p.pub.c_str(), address.data()) != 1 ||
        !Net::Router::PublicCandidate(address))
        return false;
    return HasCurrentBell(p, now);
}

// Under g.mutex. An authenticated bell must still match the local summon.
// Only the mapping worker can touch the gateway.
void RequestMapping(Peer& peer, s64 now) {
    if (g.mapping_enabled && g.mapped_until <= now && ActiveSummon(peer, now, false) &&
        peer.back.RequestMapping(now)) {
        Net::Trace::Note("mapping requested");
        g.mapping_changed.notify_all();
    }
}

// No guest signaling context is synthesized. Only the initiator with the
// outstanding nonce can respond, using the game's normal activation packet.
void ReturnKnock(const std::string& name, const Peer& p, u64 nonce, unsigned attempt) {
    const auto [ip, port] = Reach(p, attempt);
    in_addr addr{};
    NpSignaling::SignalingHandshake pkt{};
    if (!port || !nonce || name.empty() || name.size() > sizeof(pkt.online_id_to) ||
        g.name.size() > sizeof(pkt.online_id_from) || inet_pton(AF_INET, ip.c_str(), &addr) != 1 ||
        !addr.s_addr || Net::P2PIsLoopbackOnly())
        return;
    pkt.kind = static_cast<u8>(NpSignaling::HandshakeKind::ConnectBack);
    std::memcpy(pkt.online_id_from, g.name.data(), g.name.size());
    std::memcpy(pkt.online_id_to, name.data(), name.size());
    pkt.nonce = nonce;
    Net::P2PSignalingSendTo(&pkt, sizeof(pkt), addr.s_addr, htons(port));
}

// Accept a delayed drop only from the original process for that exact room.
// Old-group bell traffic is allowed only while both games are recovering it.
bool RecoveryMessage(const json& m, const std::string& from, std::string_view kind,
                     std::string_view topic) {
    const auto it = g.recovery.find(from);
    if (it == g.recovery.end() || !it->second.listen)
        return false;
    const auto& peer = it->second;
    if (peer.keys.topic != topic || peer.name != m.value("name", ""))
        return false;
    if (kind == "seamless")
        return m.value("event", "") == "drop" && m.value("value", 0ull) == peer.room &&
               LeaseMs() < peer.until;
    if (g_rejoin_origin != peer.room || !RejoinAnyArea() || m.value("rejoin", 0ull) != peer.room)
        return false;
    if (kind == "connect_back")
        return true;
    return peer.host ? kind == "claim" || kind == "seat"
                     : kind == "sign" || kind == "unsign" || kind == "join_request";
}

// An old password is never a second matchmaking group. Revalidate the route
// after decryption, before touching discovery, peer addresses or replay state.
bool PartyMessage(const json& m, const std::string& from, std::string_view kind, std::string_view topic) {
    if (g.joined_room && g.guest_route && topic == g.guest_route->topic &&
        from == g.host_from && m.value("name", "") == g.joined_host) {
        return kind == "room" || kind == "party_room" || kind == "seamless" ||
               (kind == "room_closed" && m.value("room", 0ull) == g.joined_room);
    }
    if (!g.hosting || (kind != "here" && kind != "left" && kind != "seamless" &&
                       kind != "join_request"))
        return false;
    const auto seat = g.seats.find(from);
    if (seat == g.seats.end() || !seat->second.id)
        return false;
    const auto route = g.host_routes.find(seat->second.id);
    const auto guest = g.room_guests.find(from);
    if (route == g.host_routes.end() || route->second.topic != topic ||
        guest == g.room_guests.end() || guest->second.name != m.value("name", ""))
        return false;
    return kind == "seamless" ||
           (m.value("ticket", 0ull) == seat->second.ticket &&
            m.value(kind == "here" ? "guest_room" : "room", 0ull) == g.room.room_data().room_id());
}

void Dispatch(const json& m, u32 generation, const Keys& keys) {
    const auto& topic = keys.topic;
    if (Net::PacketLogOn()) {
        Net::PacketLogLine("RELAY IN ", RelayLogText(m));
    }
    const std::string from = m.value("from", "");
    const u64 seq = m.value("seq", 0ull);
    const s64 t = m.value("t", 0ll);
    const s64 now = UnixMs();
    const auto wire_now = Net::RelayClock::MessageTime(now);
    const bool timely = Net::RelayClock::Fresh(t, wire_now);
    std::string kind = m.value("kind", "");
    std::unique_lock lock(g.mutex);
    const bool party_only = topic != g_keys_now.topic;
    const bool recovering = party_only && RecoveryMessage(m, from, kind, topic);
    if (party_only && !recovering && !PartyMessage(m, from, kind, topic))
        return;
    if (!party_only && generation != g_keys_gen.load(std::memory_order_relaxed))
        return;
    // Our name from someone else: an earlier run of ours (this PC's address and game port, sent
    // before we started: ignored below), or a friend who chose the same name. Of two friends the
    // one who started later takes digits, before signing in (OnlineName waits for this): two
    // players under one name would never see each other.
    if (!party_only && timely && !from.empty() && from != g.me && m.value("name", "") == g.name) {
        const std::string pub = m.value("pub", "");
        const auto our_start = wire_now - (LeaseMs() - g.start_tick_ms);
        const bool earlier_run = t < our_start && m.value("lan", "") == g.route.lan &&
                                 m.value("lan_port", 0) == g.route.lan_port &&
                                 (pub.empty() || g.route.pub.empty() || pub == g.route.pub);
        if (!earlier_run) {
            const s64 their_start = m.value("since", 0ll);
            if (!g.name_settled && (their_start < our_start || (their_start == our_start && from < g.me))) {
                const std::string was = g.name;
                SetName(g.name_typed.substr(0, 13) + std::to_string(100 + std::random_device{}() % 900));
                g.announce = true;
                COOP_NOTE(LOG_WARNING, "a friend is already '{}': we are '{}' this time", was, g.name);
            } else if (!g.clash_logged) {
                g.clash_logged = true;
                g.announce = true; // (once: so a newcomer under our name hears of us and moves)
                COOP_NOTE(LOG_WARNING, "another player uses our name '{}'", g.name);
            }
        }
        return;
    }
    if (from.empty() || from == g.me || !timely || m.value("name", "") == g.name ||
        !g.seen.insert({from, seq}).second) {
        return; // ours (this run, or an earlier one under our name), stale, or a second copy
    }
    if (party_only && !recovering && kind == "join_request") {
        // PartyMessage matched the retained topic, process, name, room and
        // live ticket. Only repeat the existing confirmation on that route.
        // Never enter admission, refresh the lease or change the peer address.
        const auto& seat = g.seats.at(from);
        auto ack = SeatReply(from, seat.ticket, seat.id);
        Stamp(ack);
        lock.unlock();
        if (Enabled() && !TestCut())
            SendToRelays(keys, ack, false, Relay::Scope::Party);
        return;
    }
    // A restarted game may advertise while the old seat expires, but it
    // cannot replace the live endpoint or claim the seat before release.
    const bool conflict = (kind == "join_request" || kind == "joined" || m.contains("lan")) &&
                          OtherOwner(m.value("name", ""), from);
    if (conflict && kind != "sign") {
        if (kind == "join_request" && !g.Switching() && g.hosting &&
            m.value("room", 0ull) == g.room.room_data().room_id() &&
            m.value("ticket", 0ull))
            SendSeatReply(from, m.value("ticket", 0ull), 0);
        return;
    }
    if (kind == "party_room" && (!g.joined_room || from != g.host_from || m.value("name", "") != g.joined_host))
        return;
    if (kind == "connect_back") {
        const auto name = m.value("name", "");
        const auto bell = m.value("bell", "");
        if (!m.contains("nonce") || !m.at("nonce").is_number_unsigned())
            return;
        const auto nonce = m.at("nonce").get<u64>();
        const auto it = g.peers.find(name);
        if (!nonce || m.value("to", "") != g.me || it == g.peers.end() ||
            it->second.sender != from || it->second.back.bell != bell ||
            it->second.back.answered || !ActiveSummon(it->second, LeaseMs())) {
            Net::Trace::Note("return invitation stale or unmatched");
            return;
        }
        Net::Trace::Note("return invitation accepted");
        it->second.back.answered = true;
        it->second.back.return_nonce = nonce;
        // The passive side may have no native connection yet. Give both the
        // reverse knock and the initiator's own fallback time to work.
        if (g.mapping_enabled && !it->second.back.contacted) {
            g_worker.Post(std::chrono::milliseconds(6'500), [name, from, generation, bell] {
                std::lock_guard guard(g.mutex);
                const auto peer = g.peers.find(name);
                if (generation == g_keys_gen.load(std::memory_order_relaxed) &&
                    peer != g.peers.end() && peer->second.sender == from &&
                    peer->second.back.bell == bell && peer->second.back.answered)
                    RequestMapping(peer->second, LeaseMs());
            });
        }
        COOP_NOTE(LOG_INFO, "opening return path to {}", name);
        ReturnKnock(name, it->second, nonce, 0);
        // One backup packet to the advertised port if the observed route differs.
        g_worker.Post(std::chrono::milliseconds(350), [name, from, generation, bell, nonce] {
            std::lock_guard guard(g.mutex);
            const auto peer = g.peers.find(name);
            if (generation == g_keys_gen.load(std::memory_order_relaxed) &&
                peer != g.peers.end() && peer->second.sender == from &&
                peer->second.back.bell == bell && ActiveSummon(peer->second, LeaseMs()))
                ReturnKnock(name, peer->second, nonce, 3);
        });
        return;
    }
    if (const std::string name = m.value("name", ""); !conflict && !name.empty() && m.contains("lan") &&
        (!party_only || recovering || kind == "room" || kind == "party_room" || kind == "here")) {
        Peer& p = g.peers[name];
        const s64 started = m.value("since", 0ll);
        const bool fresh = p.sender != from;
        if (fresh && p.started_ms && started && started < p.started_ms) {
            return; // delayed relay message from a superseded run of this player
        }
        // A delayed summon still matters, but must not undo a newer address.
        if (fresh || seq > p.address_seq) {
            const auto pub = m.value("pub", "");
            if (fresh) {
#ifdef BBVR_UDP_RELAY
                if (!p.sender.empty())
                    Net::UdpRelay::game_routes.Invalidate(name);
#endif
                FinishSummon(p, "peer replaced");
                p = {};
                p.sender = from;
                p.started_ms = started;
            } else if (p.pub != pub) {
                if (!p.pub.empty()) {
                    FinishSummon(p, "peer network changed");
                    p.back = {};
                }
                p.route.ForgetPaths();
                if (!p.direct.route || !p.direct.route->physical.IsV6())
                    p.direct = {};
                p.probe_reported = p.correction_reported = false;
            }
            p.address_seq = seq;
            p.account = m.value("account", 0ull);
            const bool changed_ip = p.pub != pub;
            p.pub = pub;
            const auto read_port = [&](const char* key) -> u16 {
                const auto it = m.find(key);
                if (it == m.end() || !it->is_number_unsigned())
                    return 0;
                const u64 value = it->get<u64>();
                return value <= 65535 ? static_cast<u16>(value) : 0;
            };
            const u16 pub_port = read_port("pub_port");
            const bool changed_wan = changed_ip || p.pub_port != pub_port;
            p.pub_port = pub_port;
            const u16 alternate = read_port("alt_port");
            p.route.alternate = alternate >= 1024 && alternate != p.pub_port ? alternate : 0;
            const auto lan = m.value("lan", "");
            const u16 lan_port = read_port("lan_port");
            const bool changed_lan = lan != p.lan || lan_port != p.lan_port;
            if (changed_lan)
                p.route.lan_until = 0;
            p.lan = lan;
            p.lan_port = lan_port;
            const auto checks = m.find("checks");
            p.supports_checks = checks != m.end() && checks->is_number_unsigned() && *checks == 1;
#ifdef BBVR_UDP_RELAY
            const auto relay = m.find("udp_relay");
            const auto& routes = Net::UdpRelay::game_routes;
            const bool automatic = routes.Enabled() && routes.Config().Auto();
            p.supports_relay = relay != m.end() && relay->is_number_unsigned() &&
                               *relay == (automatic ? 3 : 2);
            p.relay_public = {};
            if (automatic && p.supports_relay) {
                const auto key = m.find("relay_key");
                const auto pin = m.find("relay_pin");
                std::vector<u8> decoded;
                p.supports_relay = key != m.end() && key->is_string() &&
                    key->get_ref<const std::string&>().size() == 44 &&
                    pin != m.end() && *pin == Hex(routes.Config().server_key.data(), 16) &&
                    FromB64(key->get_ref<const std::string&>(), decoded) && decoded.size() == 32;
                if (p.supports_relay)
                    std::copy_n(decoded.begin(), 32, p.relay_public.begin());
            }
#endif
            p.ipv6 = {};
            const auto ip6 = m.find("ipv6");
            if (p.supports_checks && ip6 != m.end() && ip6->is_string() && lan_port >= 1024) {
                const auto& text = ip6->get_ref<const std::string&>();
                Net::Direct::Address6 address{};
                if (text.size() < INET6_ADDRSTRLEN && text.find('\0') == std::string::npos &&
                    inet_pton(AF_INET6, text.c_str(), address.data()) == 1 &&
                    Net::Direct::Global(address))
                    p.ipv6 = {0, htons(lan_port), address};
            }
            if (g.hosting && (changed_wan || changed_lan))
                RefreshGuestRoute(name, p);
            p.strict = m.value("strict", false);
            const auto capability = m.find("back");
            p.supports_back = capability != m.end() && capability->is_boolean() && capability->get<bool>();
            // The original reply may have bounced off the initiator's NAT.
            // Answer its challenge once at the newly advertised port, even
            // if the mapping preserved the port number.
            const auto mapped = m.find("mapped");
            if (p.back.return_nonce && !p.back.contacted && mapped != m.end() &&
                mapped->is_boolean() && mapped->get<bool>() && ActiveSummon(p, LeaseMs())) {
                ReturnKnock(name, p, p.back.return_nonce, 3);
                p.back.return_nonce = 0;
            }
        }
        // A returning hunter can have the same sender ID but have missed our
        // sign while subscribed elsewhere. Refresh once per new subscription,
        // without treating them as a new peer or restarting their connection.
        if (!party_only && kind == "here") {
            const auto generation_it = m.find("discovery_generation");
            if (generation_it != m.end() && generation_it->is_number_unsigned()) {
                const auto announced = generation_it->get<u64>();
                if (announced > p.discovery_generation && announced <= UINT32_MAX) {
                    p.discovery_generation = static_cast<u32>(announced);
                    if (!fresh && !g.my_bell.empty() && g.my_claim.empty())
                        g.sign_refresh.requested = true;
                }
            }
        }
        if (fresh) {
            const auto [a, port] = Reach(p);
            PunchTo(name, p, ProbeBurst::Discovery);
            COOP_NOTE(LOG_INFO, "{} is here (advertised at {}:{}{})", name, a, port,
                      p.strict ? "; STUN saw different ports" : "");
            RefreshDiscovery(); // the newcomer may have missed our existing sign
        }
        p.seen_ms = now;
    }
    if (kind == "seamless") {
        // An occupied room can resume searching for a missing guest. A different
        // party sharing the password must never be able to start that search.
        if (g.hosting && m.value("event", "") == "drop" &&
            m.value("value", 0ull) == g.room.room_data().room_id()) {
            auto guest = g.room_guests.find(from);
            if (guest == g.room_guests.end() || guest->second.name != m.value("name", ""))
                return;
            // The same outage may have swallowed the native leave. Retire the
            // exact old admission now so the other guest sees a separate leave
            // and join. A delayed copy must never remove a replacement seat.
            const auto seat = g.seats.find(from);
            const auto ticket = m.value("left_ticket", 0ull);
            if (ticket && seat != g.seats.end() && seat->second.ticket != ticket)
                return;
            if (ticket && seat != g.seats.end() && seat->second.id) {
                const u32 id = std::exchange(seat->second.id, 0u);
                seat->second.seen_ms = LeaseMs();
                guest->second.at_ms = now;
                RemoveGuest(id, NpMatching2::ORBIS_NP_MATCHING2_EVENT_CAUSE_MEMBER_DISAPPEARED, from);
            }
        }
        SeamlessNoteIn(from, g.host_from, m.value("trip", 0ull), m.value("event", ""), m.value("value", 0ll), now);
        return;
    }
    if (kind == "here" && g.hosting && m.value("guest_room", 0ull) == g.room.room_data().room_id()) {
        const auto seat = g.seats.find(from);
        if (seat != g.seats.end() && seat->second.id && seat->second.ticket == m.value("ticket", 0ull)) {
            seat->second.seen_ms = LeaseMs();
            if (auto peer = g.peers.find(m.value("name", "")); peer != g.peers.end() && peer->second.sender == from)
                peer->second.seen_ms = now;
        }
    }
    if (kind == "sign" || kind == "unsign") {
        auto& last = g.last_sign[from];
        if (seq <= last.first) {
            return;
        }
        last = {seq, now};
    }
    if (kind == "sign") {
        const std::string raw = m.value("raw", "");
        const json obj = json::parse(raw, nullptr, false);
        if (obj.is_object()) {
            const std::string key = obj.value("SessionId", "") + ":" + std::to_string(obj.value("UserId", 0ll));
            const auto bell = m.value("bell", "");
            const bool first = !g.signs.count(key);
            auto& sign = g.signs[key];
            const bool same = sign.from == from && sign.bell == bell;
            auto early = same ? std::move(sign.early) : nullptr;
            if (!same && !bell.empty() && bell.size() <= 64)
                early = BeginWindow(bell);
            if (first) {
                COOP_NOTE(LOG_INFO, "a summon sign from {}", m.value("name", "?"));
                if (const auto it = g.peers.find(m.value("name", ""));
                    it != g.peers.end() && it->second.sender == from) {
                    PunchTo(it->first, it->second, ProbeBurst::Discovery);
                }
            }
            sign = {raw, obj, from, now, bell, same && sign.claimed, m.value("name", ""),
                    recovering ? g_rejoin_origin : 0, std::move(early)};
        }
    } else if (kind == "unsign") {
        const auto it = g.signs.find(m.value("key", ""));
        if (it != g.signs.end() && it->second.from == from && it->second.bell == m.value("bell", "")) {
            auto peer = g.peers.find(it->second.name);
            if (peer != g.peers.end() && peer->second.sender == from &&
                peer->second.back.bell == it->second.bell && peer->second.attempt)
                ReportWindow(*peer->second.attempt, "remote sign withdrawn", &peer->second);
            g.signs.erase(it);
        }
    } else if (kind == "claim") {
        const std::string key = m.value("key", "");
        const auto bell = m.value("bell", "");
        if (g.Switching() || key != g.my_sign_key || bell.empty() || bell != g.my_bell) {
            return;
        }
        // (A rejoin's sign is for our last partner: another group's host sharing the password who
        // happens to search now does not take it. code review 12-12.)
        // (His name too: a host whose game closed and who started it again is a new `from`.)
        if (RejoinAnyArea() && from != g.host_from &&
            (g.host_name.empty() || m.value("name", "") != g.host_name)) {
            LOG_INFO(Lib_NpMatching2, "friends: {} summons us during a rejoin, but is not our partner: not taken",
                     m.value("name", "?"));
            return;
        }
        if (!g.my_claim.empty())
            return;
        COOP_NOTE(LOG_INFO, "{} summons us (attempt {:016x})", m.value("name", "?"),
                  Probe::AttemptId(bell));
        g.my_claim = m.value("raw", "");
        if (auto it = g.peers.find(m.value("name", "")); it != g.peers.end() &&
            it->second.sender == from && !g.my_claim.empty()) {
            // Bind even the first outgoing probe to the accepted claim.
            ArmSummon(it->second, bell, {});
            PunchTo(it->first, it->second, ProbeBurst::Summon, bell);
        } else if (g.early) {
            ReportWindow(*g.early, "guest cannot arm claim");
        }
        g.claim_retry_ms = 0;
        std::vector<u8> bytes;
        shadnet::CreateJoinRoomResponse details;
        if (FromB64(m.value("details", ""), bytes) && details.ParseFromArray(bytes.data(), static_cast<int>(bytes.size()))) {
            const auto room = details.room_data().room_id();
            // The claim bootstraps discovery. A delayed claim must preserve the
            // host roster (and its revision) if the announcement already arrived.
            if (room && !g.closed_rooms.contains({room, m.value("name", "")})) {
                g.rooms.try_emplace(room, RemoteRoom{m.value("name", ""), std::move(details), now, 0, from});
            }
        }
    } else if (kind == "dungeon" || kind == "dungeon_reply" || kind == "dungeon_ask") {
        lock.unlock(); // Disk and layout assembly only need the dungeon lock.
        OnDungeonMessage(kind, m, from, now);
    } else if (kind == "ask") {
        // A guest joining our room has not heard of it yet: send it again now.
        if (g.hosting && g.room.room_data().room_id() == m.value("room", 0ull)) {
            if (!g.room_changed) {
                COOP_NOTE(LOG_INFO, "{} asks for our room: sending it again", m.value("name", "?"));
            }
            g.room_changed = true;
        }
    } else if (kind == "room_closed") {
        const auto room = m.value("room", 0ull);
        const auto name = m.value("name", "");
        const auto known = g.rooms.find(room);
        if (!room || name.empty() ||
            (room == g.joined_room && (from != g.host_from || name != g.joined_host)) ||
            (known != g.rooms.end() && known->second.sender != from)) {
            return;
        }
        if (!party_only)
            g.closed_rooms[{room, name}] = now;
        if ((room == g.joined_room && name == g.joined_host) ||
            (known != g.rooms.end() && known->second.owner == name) ||
            (room == g.pending_room && g.seat_reply && name == g.pending_host)) {
            LoseHostedRoom(room, NpMatching2::ORBIS_NP_MATCHING2_EVENT_CAUSE_LEAVE_ACTION);
        }
    } else if (kind == "room" || kind == "party_room") {
        std::vector<u8> bytes;
        shadnet::CreateJoinRoomResponse details;
        if (FromB64(m.value("details", ""), bytes) && details.ParseFromArray(bytes.data(), static_cast<int>(bytes.size()))) {
            const u64 id = details.room_data().room_id();
            const auto name = m.value("name", "");
            if (!id || g.closed_rooms.contains({id, name}) ||
                (id == g.joined_room && (from != g.host_from || name != g.joined_host))) {
                return;
            }
            const auto revision = m.value("revision", 0ull);
            if ((party_only || kind == "party_room") && id != g.joined_room)
                return; // Only the joined room can refresh through a retained route.
            auto& ad = g.rooms[id];
            if ((!ad.sender.empty() && (ad.sender != from || revision < ad.revision)) ||
                (id == g.joined_room && revision < g.joined_revision)) {
                return;
            }
            GuestOwners owners;
            if (id == g.joined_room || id == g.pending_room)
                owners = ReadGuestRoutes(m, details);
            if (id == g.joined_room && revision > ad.revision)
                RememberReplacedRoutes(ad, details, owners);
            ad = {name, std::move(details), now, revision, from, std::move(owners), SupportsWalls(m)};
            if (id == g.joined_room) {
                SyncGuestMembers(id, ad);
            }
        }
    } else if (kind == "seat") {
        if (g.Switching() || !g.pending_join || g.seat_reply || g.seat_full || m.value("to", "") != g.me ||
            m.value("ticket", 0ull) != g.pending_join || m.value("room", 0ull) != g.pending_room) {
            return;
        }
        if (g.closed_rooms.contains({g.pending_room, m.value("name", "")})) {
            return;
        }
        const auto owner = g.rooms.find(g.pending_room);
        if (owner != g.rooms.end() &&
            (owner->second.sender != from || owner->second.owner != m.value("name", ""))) {
            return;
        }
        if (m.value("full", false)) {
            g.seat_full = true;
            return;
        }
        std::vector<u8> bytes;
        shadnet::CreateJoinRoomResponse details;
        if (FromB64(m.value("details", ""), bytes) &&
            details.ParseFromArray(bytes.data(), static_cast<int>(bytes.size())) &&
            details.room_data().room_id() == g.pending_room) {
            g.pending_host = m.value("name", "");
            g.seat_from = from;
            g.seat_revision = m.value("revision", 0ull);
            g.seat_walls = SupportsWalls(m);
            g.seat_owners = ReadGuestRoutes(m, details);
            g.seat_reply = std::move(details);
        }
    } else if (kind == "join_request" || kind == "joined" || kind == "left") {
        // Until the new keys are ready we still hear the old group's requests.
        // Let existing guests leave, but don't give out new seats there.
        if (g.Switching() && kind != "left") {
            return;
        }
        // Only the room's owner raises the event; a guest learns of others from the owner's room.
        const u64 room = m.value("room", 0ull);
        std::vector<u8> bytes;
        shadnet::MatchingRoomMemberData member;
        if (!g.hosting || g.room.room_data().room_id() != room || !FromB64(m.value("member", ""), bytes) ||
            !member.ParseFromArray(bytes.data(), static_cast<int>(bytes.size()))) {
            return;
        }
        auto* members = g.room.mutable_members();
        auto it = std::find_if(members->begin(), members->end(),
                               [&](const auto& x) { return x.npid() == member.npid(); });
        if (member.npid().empty() || member.npid() == g.name || member.npid() != m.value("name", "")) {
            return;
        }
        const auto ticket = m.value("ticket", 0ull);
        auto* rd = g.room.mutable_room_data();
        const u32 limit = std::min<u32>(32, rd->max_slot());
        if (kind != "left" && g_rejoin_origin && RejoinAnyArea() &&
            !EligibleGuest(from, member.npid(), g_rejoin_origin, now)) {
            if (kind == "join_request" && ticket) {
                SendSeatReply(from, ticket, 0);
            }
            return;
        }
        if (kind == "join_request") {
            if (!ticket) {
                return;
            }
            auto& seat = g.seats[from];
            if (ticket < seat.ticket || (ticket == seat.ticket && !seat.id)) {
                return;
            }
            u32 id = it == members->end() ? 2 : it->member_id();
            if (it == members->end()) {
                while (id <= limit && (rd->joined_slot_mask() & (1u << (id - 1)))) {
                    ++id;
                }
            }
            if (id > limit || (it == members->end() && !rd->open_public_slots())) {
                // Retry a lost full reply on the same ticket.
                seat.seen_ms = LeaseMs();
                SendSeatReply(from, ticket, 0);
                return;
            }
            if (it != members->end() && (seat.id != id || seat.ticket != ticket)) {
                // Only a newer ticket from this same process can replace its seat.
                if (seat.id != id) {
                    SendSeatReply(from, ticket, 0);
                    return;
                }
                RemoveGuest(id, NpMatching2::ORBIS_NP_MATCHING2_EVENT_CAUSE_MEMBER_DISAPPEARED, from);
                it = members->end();
            }
            if (it != members->end()) {
                seat.seen_ms = LeaseMs();
                SendSeatReply(from, ticket, id);
                return;
            }
            seat = {ticket, LeaseMs(), id};
            if (recovering)
                g.host_routes.insert_or_assign(id, keys);
            if (g.mapped_until)
                g.mapping_changed.notify_all();
            member.set_member_id(id);
            member.set_is_owner(false);
        } else if (kind == "left" && ticket) {
            auto& seat = g.seats[from];
            if (ticket < seat.ticket) {
                return;
            }
            const auto held = seat.id;
            seat = {ticket, LeaseMs(), 0};
            if (!held || it == members->end() || held != it->member_id()) {
                return;
            }
            member = *it;
            if (const auto guest = g.room_guests.find(from); guest != g.room_guests.end()) {
                guest->second.at_ms = now; // (left: a rejoin still counts him for a minute)
            }
        } else if (kind == "left" && it != members->end() &&
                   std::any_of(g.seats.begin(), g.seats.end(), [&](const auto& entry) {
                       return entry.second.id == it->member_id();
                   })) {
            return; // A leave without a ticket cannot release a confirmed seat.
        }
        if (kind != "left" && it == members->end()) {
            if (member.member_id() < 2 || member.member_id() > limit || !rd->open_public_slots() ||
                (rd->joined_slot_mask() & (1u << (member.member_id() - 1)))) {
                return;
            }
            *members->Add() = member;
            ++g.hosted_revision;
            auto* rd = g.room.mutable_room_data();
            rd->set_joined_slot_mask(rd->joined_slot_mask() | (1u << (member.member_id() - 1)));
            const bool supported = kind == "join_request" && SupportsWalls(m);
            const bool open = g.wall_guests.Update(member.member_id(), supported, rd->joined_slot_mask());
            VR::Coop::Walls::Publish(rd->room_id(), open);
            rd->set_open_public_slots(rd->open_public_slots() > 0 ? rd->open_public_slots() - 1 : 0);
            if (const auto p = g.peers.find(member.npid());
                p != g.peers.end() && p->second.sender == from) {
                const auto& peer = p->second;
                const auto [a, port] = Reach(peer);
                member.set_addr(a);
                member.set_port(port);
                // The host's native event keeps its proven NAT port. Other
                // guests need the published port, not the host-specific one.
                auto& published = *members->rbegin();
                if (a == peer.pub && peer.pub_port >= 1024 && PublicGuestAddress(a)) {
                    published.set_addr(a);
                    published.set_port(peer.pub_port);
                } else {
                    published.set_addr(peer.lan);
                    published.set_port(peer.lan_port);
                }
            }
            if (kind == "join_request") {
                SendSeatReply(from, ticket, member.member_id());
            }
            g.room_changed = true;
            // (Our party for a rejoin: those who joined a room of ours, not one whose summon we only
            // asked for. Kept across the rejoin's new room, so the second of two guests is still
            // ours after the first is back: code review 12-12.)
            std::erase_if(g.party.recent, [now](const auto& e) { return now - e.second.at_ms > HostParty::LifetimeMs; });
            g.party.recent[from] = {member.npid(), now};
            g.room_guests[from] = {member.npid(), 0};
            PrioritizeDiscovery();
            g.last_admission_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                      Clock::now().time_since_epoch()).count();
            g.admission_ns[member.member_id() - 1] = g.last_admission_ns;
            COOP_NOTE(LOG_INFO, "{} joined our room as member {} ({}:{})", member.npid(),
                     member.member_id(), member.addr(), member.port());
            const u32 ctx = g.ctx_id;
            PostForLogin(g.login, std::chrono::milliseconds(40), [ctx, room, member](auto& client) {
                RaiseMemberEvent(&client, ctx, room, NpMatching2::ORBIS_NP_MATCHING2_ROOM_EVENT_MEMBER_JOINED, member, 0);
            });
        } else if (kind == "left" && it != members->end()) {
            RemoveGuest(it->member_id(), NpMatching2::ORBIS_NP_MATCHING2_EVENT_CAUSE_LEAVE_ACTION, from);
        }
    }
}

json Here() {
    Net::EnsureP2PTransport();
    std::lock_guard lock(g.mutex);
    // Stamp fills the LAN marker and all other route fields on each send.
    return {{"name", g.name}, {"account", g.account}, {"lan", nullptr}, {"back", true}};
}

// An empty native body means a discovery refresh. Recheck after Here() as a
// claim, a Silencing Blank or a room change can race either send path.
void PublishSign(const std::string& bell, const std::string& native = {}) {
    if (!Enabled() || TestCut()) {
        return;
    }
    json sign = Here();
    sign["kind"] = "sign";
    sign["bell"] = bell;
    if (!native.empty()) {
        sign["raw"] = native;
    }
    Keys keys;
    bool pinned = false;
    {
        std::lock_guard lock(g.mutex);
        if (g.Switching() || bell != g.my_bell || !g.my_claim.empty()) {
            return;
        }
        if (native.empty()) {
            if (!g.sign_refresh.TakeRefresh(LeaseMs())) {
                return;
            }
            sign["raw"] = g.sign_refresh.body;
        }
        if (g_rejoin_origin && RejoinAnyArea())
            sign["rejoin"] = g_rejoin_origin;
        if (const auto* route = RecoveryRoute(g.host_from)) {
            keys = *route;
            pinned = true;
        } else {
            keys = g_keys_now;
        }
        Stamp(sign);
    }
    SendToRelays(keys, sign, false, pinned ? Relay::Scope::Party : Relay::Scope::Discovery);
}

std::string RoomBlob() {
    return ToB64(reinterpret_cast<const u8*>(g.room.SerializeAsString().data()), g.room.ByteSizeLong());
}

#ifdef BBVR_UDP_RELAY
void RefreshUdpRelay();
#endif

// Sends only what changed, and who we are now and then: the public relays ration requests.
void Heartbeat(bool discovered) {
    s64 here_ms = 0, room_ms = 0;
    const s64 start_ms = UnixMs();
    Probe::StunBackoff backoff;
    auto last_stun = Clock::now();
    auto next_stun = last_stun + backoff.Next(discovered);
    std::future<bool> lookup;
    s64 next_note_ms = start_ms + 60'000;
    for (;;) {
        const s64 now = UnixMs();
        if (now >= next_note_ms) {
            // (coop.txt: who this game has heard of on the relays, every 2 minutes after the first)
            next_note_ms = now + 120'000;
            std::string who;
            {
                std::lock_guard lock(g.mutex);
                for (const auto& [name, p] : g.peers) {
                    if (name != g.name && p.seen_ms != 0) {
                        who += fmt::format(" '{}' ({} s ago)", name, (now - p.seen_ms) / 1000);
                    }
                }
            }
            COOP_NOTE(LOG_INFO, "{} s in: friends heard of on the relays:{}", (now - start_ms) / 1000,
                      who.empty() ? " none yet (check the password on both PCs)" : who);
        }
        static s64 punch_ms = 0;
        if (now - punch_ms >= PunchIntervalMs) {
            // (Keeps our router open to friends heard of lately, whoever summons whom.)
            punch_ms = now;
            std::vector<ProbeTarget> targets;
            {
                std::lock_guard lock(g.mutex);
                for (const auto& [name, p] : g.peers) {
                    if (name != g.name && p.seen_ms != 0 && now - p.seen_ms < 120'000) {
                        targets.push_back(PrepareProbe(p));
                    }
                }
            }
            for (const auto& target : targets) {
                target.Send();
            }
        }
        // A failed DNS lookup or a silent server must not stall presence or
        // room leases. Only one round can own the STUN transaction table.
        if (lookup.valid() && lookup.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            discovered = lookup.get();
            last_stun = Clock::now();
            next_stun = last_stun + backoff.Next(discovered);
        }
        u64 guest_room = 0, ticket = 0;
        std::optional<Keys> guest_route;
        std::vector<Keys> host_routes;
        json room_fields;
        u32 generation;
        bool here = false;
        u64 revision = 0;
        std::string details, refresh_bell;
        auto stun_due = next_stun;
        {
            std::lock_guard lock(g.mutex);
            // Backoff can reach 30 s while idle. During a join, cap a failed
            // round's wait at 3 s without resetting backoff or overlapping probes.
            if (!discovered && g.login && g.route.pub.empty() &&
                Clock::now() < g.summon_discovery_until)
                stun_due = std::min(next_stun, last_stun + std::chrono::seconds(3));
            here = g.announce || now - here_ms > 30'000;
            g.announce = false;
            generation = g_keys_gen.load(std::memory_order_relaxed);
            const auto lease_now = LeaseMs();
            if (g.sign_refresh.Due(lease_now) && g.my_claim.empty()) {
                refresh_bell = g.my_bell;
            }
            for (auto& [sender, seat] : g.seats) {
                if (seat.id && lease_now - seat.seen_ms > RoomLeaseMs) {
                    if (const auto guest = g.room_guests.find(sender); guest != g.room_guests.end()) {
                        guest->second.at_ms = now; // (gone by timeout: as a leave)
                    }
                    COOP_NOTE(LOG_INFO, "a guest of ours went unheard for {} s: the link is lost",
                             RoomLeaseMs / 1000);
                    RemoveGuest(seat.id, NpMatching2::ORBIS_NP_MATCHING2_EVENT_CAUSE_MEMBER_DISAPPEARED, sender);
                    seat.id = 0;
                    seat.seen_ms = LeaseMs();
                }
            }
            if (g.joined_room && lease_now - g.joined_seen_ms > RoomLeaseMs) {
                COOP_NOTE(LOG_INFO, "our host's room went unheard for {} s: the link is lost",
                         RoomLeaseMs / 1000);
                LoseHostedRoom(g.joined_room, NpMatching2::ORBIS_NP_MATCHING2_EVENT_CAUSE_MEMBER_DISAPPEARED);
            }
            if (here && g.joined_room) {
                guest_room = g.joined_room;
                ticket = g.joined_ticket;
                guest_route = g.guest_route;
            }
            if (g.hosting && (g.room_changed || now - room_ms > 30'000)) {
                host_routes = HostRoutes();
                AddGuestRoutes(room_fields);
                details = RoomBlob();
                revision = g.hosted_revision;
                g.room_changed = false;
            }
            if (!g.recovery.empty() && std::erase_if(g.recovery, [lease_now](const auto& e) {
                    return lease_now >= e.second.until &&
                           !(e.second.room == g_rejoin_origin && RejoinAnyArea());
                }))
                g_worker.Post(std::chrono::milliseconds(0), RefreshSubscriptions);
            std::erase_if(g.closed_rooms, [now](const auto& r) { return now - r.second > 120'000; });
            std::erase_if(g.rooms, [now](const auto& r) { return r.first != g.joined_room && now - r.second.seen_ms > 90'000; });
            std::erase_if(g.signs, [now](const auto& s) { return now - s.second.seen_ms >= SignLifetimeMs; });
            std::erase_if(g.seats, [lease_now](const auto& s) {
                return !s.second.id && lease_now - s.second.seen_ms > RoomLeaseMs;
            });
            for (auto& [_, peer] : g.peers) {
                if (peer.attempt && now - peer.seen_ms > 120'000 && !LivePeer(peer))
                    FinishSummon(peer, "peer expired");
                if (peer.direct.route && !LivePeer(peer) && !HasCurrentBell(peer, lease_now))
                    peer.direct = {};
            }
            std::erase_if(g.last_sign, [now](const auto& s) { return now - s.second.second > 120'000; });
            std::erase_if(g.peers, [now](const auto& p) {
                return now - p.second.seen_ms > 120'000 && !LivePeer(p.second);
            });
            if (g.seen.size() > 4096) {
                g.seen.clear();
            }
        }
#ifdef BBVR_UDP_RELAY
        if (Net::UdpRelay::game_routes.Enabled())
            RefreshUdpRelay();
#endif
        if (!lookup.valid() && Clock::now() >= stun_due)
            lookup = std::async(std::launch::async, AskStun);
        if (!refresh_bell.empty()) {
            PublishSign(refresh_bell);
        }
        if (here) {
            here_ms = now;
            json h = Here();
            h["kind"] = "here";
            if (guest_route) {
                auto presence = h;
                presence["guest_room"] = guest_room;
                presence["ticket"] = ticket;
                PublishParty(std::move(presence), {*guest_route});
            } else if (guest_room) {
                h["guest_room"] = guest_room;
                h["ticket"] = ticket;
            }
            if (generation)
                h["discovery_generation"] = generation;
            Publish(std::move(h), false, generation);
        }
        if (!details.empty()) {
            room_ms = now;
            json r = Here();
            for (auto& [key, value] : room_fields.items())
                r[key] = std::move(value);
            r["kind"] = "room";
            r["details"] = details;
            r["revision"] = revision;
            if (!host_routes.empty()) {
                r["kind"] = "party_room";
                PublishParty(r, host_routes);
                r["kind"] = "room";
            }
            Publish(std::move(r), false, generation);
        }
        std::this_thread::sleep_for(std::chrono::seconds(1));
    }
}

#ifdef BBVR_UDP_RELAY
// The host name the relay's address is looked up by. Empty: the configured
// address only. Set once, before the heartbeat starts.
std::string g_relay_name;

// The pinned key is what the game trusts, never the address: a wrong answer
// can only leave the relay unreachable, as when it is down. Look the name up
// on a thread of its own (a lookup can block for seconds), at the earliest
// when a co-op partner is there, then every ten minutes while one is. The
// configured address stays until a lookup gives a usable public one.
void LocateRelay() {
    static std::atomic<bool> looking{};
    static std::atomic<s64> next_ms{};
    static bool first = true; // heartbeat thread only
    const s64 now = UnixMs();
    if (g_relay_name.empty() || now < next_ms.load() || looking.exchange(true))
        return;
    auto& routes = Net::UdpRelay::game_routes;
    if (first)
        routes.Locating(true);
    first = false;
    std::thread([] {
        static u32 noted = 1; // 1: nothing noted yet (never a valid address)
        auto& routes = Net::UdpRelay::game_routes;
        const u32 ip = Resolve(g_relay_name);
        Net::Router::Ip bytes{};
        std::memcpy(bytes.data(), &ip, 4);
        const bool usable = ip && Net::Router::PublicCandidate(bytes);
        const u32 built_in = routes.Config().server.ip;
        const auto text = [](u32 at) {
            const auto* b = reinterpret_cast<const u8*>(&at);
            return fmt::format("{}.{}.{}.{}", b[0], b[1], b[2], b[3]);
        };
        if (usable)
            routes.Locate(ip);
        routes.Locating(false);
        if (const u32 result = usable ? ip : 0; result != noted) {
            noted = result;
            if (!usable) {
                COOP_NOTE(LOG_INFO, "UDP relay: {} gave no usable address, keeping {}", g_relay_name,
                          text(routes.Server().ip));
            } else if (ip == built_in) {
                COOP_NOTE(LOG_INFO, "UDP relay: {} is at {}, the built-in address", g_relay_name,
                          text(ip));
            } else {
                COOP_NOTE(LOG_INFO, "UDP relay: {} is at {} (built in: {})", g_relay_name, text(ip),
                          text(built_in));
            }
        }
        next_ms.store(UnixMs() + (usable ? 600'000 : 60'000));
        looking.store(false);
    }).detach();
}
#endif

// One discovery loop per process, started at boot or on the first in-game password.
void StartDiscovery() {
#ifdef BBVR_UDP_RELAY
    const bool allow_relay = Env("BBVR_RELAY_OFF") != "1";
    const auto file = Env("BBVR_RELAY_FILE");
    const bool test = Env("BBVR_RELAY_TEST") == "1";
    if (allow_relay && !file.empty()) {
        const bool ok = Net::UdpRelay::game_routes.Configure(
            file.c_str(), Net::UdpRelay::WallSeconds(), Net::P2PIsLoopbackOnly(), test);
        COOP_NOTE(LOG_INFO, "UDP fallback {}", !ok ? "unavailable, using direct" :
                  test ? "configured (prefer relay for testing)" : "configured");
#ifdef BBVR_RELAY_PIN
    } else if (allow_relay) {
        constexpr std::string_view pin = BBVR_RELAY_PIN;
        static_assert(pin.size() == 84);
        std::array<u8, 42> profile{};
        const auto digit = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
        for (size_t i = 0; i < profile.size(); ++i)
            profile[i] = static_cast<u8>(16 * digit(pin[2 * i]) + digit(pin[2 * i + 1]));
        const bool ok = Net::UdpRelay::game_routes.ConfigureProfile(
            profile, Net::P2PIsLoopbackOnly(), test);
        COOP_NOTE(LOG_INFO, "automatic UDP fallback {}", !ok ? "unavailable, using direct" :
                  test ? "configured (prefer relay for testing)" : "configured");
#ifdef BBVR_RELAY_HOST
        g_relay_name = BBVR_RELAY_HOST;
#endif
#endif
    }
    // BBVR_RELAY_HOST=<name> looks another name up, =0 none. A one-PC test
    // (loopback only) keeps its explicit local address.
    if (const auto host = Env("BBVR_RELAY_HOST"); !host.empty())
        g_relay_name = host == "0" ? std::string{} : host;
    if (!Net::UdpRelay::game_routes.Enabled() || Net::P2PIsLoopbackOnly())
        g_relay_name.clear();
#endif
    const bool discovered = AskStun();
    for (auto& r : g_relays) {
        std::thread(RelaySender, r.get()).detach();
        std::thread(r->mqtt ? MqttRun : NtfyRun, r.get()).detach();
    }
    std::thread(Heartbeat, discovered).detach();
}

// ---- the matchmaking requests --------------------------------------------------------------------
std::vector<u8> Blob(const google::protobuf::MessageLite& msg) {
    const std::string s = msg.SerializeAsString();
    std::vector<u8> out(4 + s.size());
    const u32 n = static_cast<u32>(s.size());
    out[0] = static_cast<u8>(n), out[1] = static_cast<u8>(n >> 8), out[2] = static_cast<u8>(n >> 16), out[3] = static_cast<u8>(n >> 24);
    std::memcpy(out.data() + 4, s.data(), s.size());
    return out;
}

template <typename T>
bool Parse(const std::vector<u8>& payload, T& out) {
    if (payload.size() < 4) {
        return false;
    }
    const u32 n = payload[0] | (payload[1] << 8) | (payload[2] << 16) | (static_cast<u32>(payload[3]) << 24);
    return n <= payload.size() - 4 && n <= std::numeric_limits<int>::max() &&
           out.ParseFromArray(payload.data() + 4, static_cast<int>(n));
}

void Reply(const LoginPtr& login, ShadNet::CommandType cmd, u64 pkt_id, ShadNet::ErrorType err, std::vector<u8> body,
           std::chrono::milliseconds delay = std::chrono::milliseconds(60)) {
    PostForLogin(login, delay, [cmd, pkt_id, err, body = std::move(body)](auto& client) {
        if (client.onAsyncReply) {
            client.onAsyncReply(cmd, pkt_id, err, body);
        }
    });
}

void RaiseMemberEvent(ShadNet::ShadNetClient* client, u32 ctx, u64 room, u32 event,
                      const shadnet::MatchingRoomMemberData& m, u32 cause) {
    if (client == nullptr || !client->onRoomEvent) {
        return;
    }
    ShadNet::NotifyRoomEvent n{};
    n.ctx_id = ctx;
    n.room_id = room;
    n.event = event;
    n.event_cause = cause;
    n.member_npid = m.npid();
    n.member_account_id = m.account_id();
    n.member_platform = m.platform();
    n.member_id = m.member_id();
    n.member_team_id = m.team_id();
    n.member_is_owner = m.is_owner();
    n.member_join_date = m.join_date();
    n.member_nat_type = m.nat_type();
    n.member_flag_attr = m.flag_attr();
    n.member_group_id = m.group_id();
    n.member_addr = m.addr();
    n.member_port = m.port();
    for (const auto& a : m.bin_attrs_internal()) {
        ShadNet::MatchingBinAttr b{};
        b.attr_id = a.attr_id();
        b.update_date = a.update_date();
        b.update_member_id = a.update_member_id();
        b.data.assign(a.data().begin(), a.data().end());
        n.member_bin_attrs.push_back(std::move(b));
    }
    client->onRoomEvent(n);
}

shadnet::MatchingRoomMemberData Member(u32 id, bool owner, u32 team,
                                       const google::protobuf::RepeatedPtrField<shadnet::MatchingBinAttr>& attrs) {
    const auto [addr, port] = OurAddress();
    shadnet::MatchingRoomMemberData m;
    std::lock_guard lock(g.mutex);
    m.set_npid(g.name);
    m.set_member_id(id);
    m.set_team_id(team);
    m.set_is_owner(owner);
    *m.mutable_bin_attrs_internal() = attrs;
    m.set_join_date(static_cast<u64>(UnixMs()) * 1000);
    m.set_addr(addr);
    m.set_port(port);
    m.set_account_id(g.account);
    m.set_platform(1);
    return m;
}

// Under g.mutex, stamp the cancellation after any previous advertisement.
// Seal and send off-thread. Only these withdrawals can follow a retired topic,
// always encrypted with its original key, even if the relay queue is stalled.
void QueueWithdrawal(json msg, Keys keys = KeysNow()) {
    if (!Enabled() || TestCut())
        return;
    Stamp(msg);
    g_worker.Post(std::chrono::milliseconds(0), [keys = std::move(keys), msg = std::move(msg)] {
        SendToRelays(keys, msg, false, Relay::Scope::Withdrawal);
    });
}

// Under g.mutex. Only a native poll can extend the search's original lease.
bool CanCarrySign() {
    return !g.my_sign_key.empty() && !g.joined_room && !g.hosting &&
           !g.sign_refresh.body.empty() && LeaseMs() < g.sign_refresh.expires;
}

void WithdrawSign(bool ring_again = false) {
    if (!g.Switching() && !g.my_bell.empty()) {
        const auto* route = RecoveryRoute(g.host_from);
        QueueWithdrawal({{"kind", "unsign"}, {"key", g.my_sign_key}, {"bell", g.my_bell},
                         {"name", g.name}, {"rejoin", g_rejoin_origin}}, route ? *route : g_keys_now);
    }
    // Keep the game's current search, never another hunter's claim. Rotate
    // the ID so a late answer cannot take the new bell, even on A -> B -> A.
    if (ring_again && (g.my_claim.empty() || g.pending_join) && CanCarrySign()) {
        EndGuestWindow();
        g.my_claim.clear();
        g.claim_retry_ms = 0;
        g.my_bell = g.me + "/" + std::to_string(++g.next_bell);
        StartGuestWindow();
        g.sign_refresh.requested = true;
    } else {
        ForgetSign();
    }
}

void LeaveNotice(u64 room, u64 ticket, u32 member_id, const std::string& name, Keys keys = KeysNow()) {
    shadnet::MatchingRoomMemberData member;
    member.set_npid(name);
    member.set_member_id(member_id);
    const auto blob = member.SerializeAsString();
    QueueWithdrawal({{"name", name}, {"kind", "left"}, {"ticket", ticket}, {"room", room},
                     {"member", ToB64(reinterpret_cast<const u8*>(blob.data()), blob.size())}},
                    std::move(keys));
}

// Leave on the group where the host last confirmed this seat, even after
// several edits. Never publish the old ticket to an unrelated group.
void LeaveGuestRoom() {
    if (g.joined_room && g.joined_ticket) {
        LeaveNotice(g.joined_room, g.joined_ticket, g.joined_member, g.name,
                    g.guest_route ? *g.guest_route : KeysNow());
    }
    g.rooms.erase(g.joined_room);
    ReleaseGuestRoute();
    VR::Coop::Walls::Leave(g.joined_room);
    g.joined_room = g.joined_member = g.joined_ticket = 0;
}

// Keep the reservation cancellable through the reply delay. Commit only at
// dispatch, under the same lock as password edits. No client callback runs
// under that lock, and roster events still follow the game's join reply.
void DeliverSeat(ShadNet::ShadNetClient& client, u64 pkt_id, u64 room, u64 ticket) {
    using C = ShadNet::CommandType;
    using E = ShadNet::ErrorType;
    std::optional<shadnet::CreateJoinRoomResponse> details;
    {
        std::unique_lock lock(g.mutex);
        if (g.pending_join != ticket || g.pending_room != room || !g.seat_reply) {
            lock.unlock();
            if (client.onAsyncReply)
                client.onAsyncReply(C::JoinRoom, pkt_id, E::RoomMissing, {});
            return;
        }
        g.pending_join = g.pending_room = 0;
        auto route = std::exchange(g.pending_route, std::nullopt);
        auto owners = std::move(g.seat_owners);
        details.swap(g.seat_reply);
        if (!client.onAsyncReply) {
            LeaveNotice(room, ticket, 0, g.name, route.value_or(g_keys_now));
            return;
        }
        const u32 id = details->me_member_id();
        const auto& members = details->members();
        if (id < 2 || id > 32 || std::none_of(members.begin(), members.end(), [&](const auto& m) {
                return m.member_id() == id && m.npid() == g.name;
            })) {
            LeaveNotice(room, ticket, 0, g.name, route.value_or(g_keys_now));
            lock.unlock();
            client.onAsyncReply(C::JoinRoom, pkt_id, E::Malformed, {});
            return;
        }
        BindGuestOwners(owners);
        // Cache direct-only routes across password edits, but keep both
        // host-supplied candidates intact until after we copy the roster.
        for (auto& member : *details->mutable_members()) {
            const auto it = owners.find(member.npid());
            if (it == owners.end() || !it->second.port)
                SetGuestEndpoint(member);
        }
        g.joined_members.fill({});
        for (const auto& m : members) {
            if (m.member_id() < g.joined_members.size()) {
                g.joined_members[m.member_id()] = {m.npid(), m.join_date()};
            }
        }
        // The seat may beat the first advertisement. Keep the authenticated
        // roster available to native owner and signaling lookups immediately.
        auto& roster = g.rooms[room];
        if (roster.sender != g.seat_from || roster.revision <= g.seat_revision)
            roster = {g.pending_host, *details, UnixMs(), g.seat_revision, g.seat_from,
                      std::move(owners), g.seat_walls};
        if (!g.joined_owners.empty()) {
            for (auto& member : *details->mutable_members()) {
                const auto it = g.joined_owners.find(member.npid());
                if (it != g.joined_owners.end() && it->second.port)
                    SetGuestEndpoint(member);
            }
        }
        g.joined_delivered = false;
        g.joined_revision = g.seat_revision;
        g.guest_route = std::move(route);
        ClearRecovery();
        g.joined_room = g.last_joined_room = room;
        // If a newer roster beat this reply, SyncGuestMembers validates it below.
        VR::Coop::Walls::Publish(room, g.seat_walls && roster.revision == g.seat_revision);
        PrioritizeDiscovery();
        g.host_from = std::move(g.seat_from);
        g.host_name = g.pending_host;
        g.joined_member = id;
        g.joined_ticket = g.last_joined_ticket = ticket;
        g.joined_host = g.pending_host;
        g.joined_seen_ms = LeaseMs();
        if (g.mapped_until)
            g.mapping_changed.notify_all();
    }
    shadnet::JoinRoomReply rep;
    rep.set_room_id(room);
    rep.set_member_id(details->me_member_id());
    rep.set_max_slots(details->room_data().max_slot());
    rep.set_flags(details->room_data().flags());
    rep.set_cur_members(static_cast<u32>(details->members_size()));
    rep.mutable_details()->Swap(&*details);
    COOP_NOTE(LOG_INFO, "we have a seat in room {:#x}: the game joins it", room);
    client.onAsyncReply(C::JoinRoom, pkt_id, E::NoError, Blob(rep));
    std::lock_guard lock(g.mutex);
    if (g.joined_room == room && g.joined_ticket == ticket) {
        g.joined_delivered = true;
        if (const auto ad = g.rooms.find(room); ad != g.rooms.end()) {
            SyncGuestMembers(room, ad->second);
        }
    }
}

// The host serializes admissions. A guest succeeds only with its own ticket and the
// member ID in the host's reply. All retries use that same ticket.
void AwaitSeat(const LoginPtr& login, u64 pkt_id, u64 room, u64 ticket, const json& request,
               int tries, bool deferred = false) {
    using C = ShadNet::CommandType;
    using E = ShadNet::ErrorType;
    bool full = false;
    bool switching = false;
    u32 generation{};
    std::string host;
    {
        std::lock_guard lock(g.mutex);
        if (g.pending_join != ticket) {
            Reply(login, C::JoinRoom, pkt_id, E::RoomMissing, {});
            return;
        }
        if (g.seat_reply) {
            PostForLogin(login, std::chrono::milliseconds(60), [room, ticket, pkt_id](auto& client) {
                DeliverSeat(client, pkt_id, room, ticket);
            });
            return;
        }
        full = g.seat_full;
        if (g_rejoin_origin && RejoinAnyArea())
            host = g.host_from;
        switching = g.Switching();
        generation = g_keys_gen.load(std::memory_order_relaxed);
        if (full || !tries) {
            if (!switching)
                LeaveNotice(room, ticket, 0, g.name, g.pending_route.value_or(g_keys_now));
            g.pending_join = g.pending_room = 0;
            g.pending_route.reset();
        }
    }
    if (full || !tries) {
        COOP_NOTE(LOG_INFO, "joining room {:#x} failed: {}", room,
                  full ? "the room is full" : "no seat from the host over the relays in 16 s");
        Reply(login, C::JoinRoom, pkt_id, full ? E::RoomFull : E::RoomMissing, {});
    } else {
        // A new request can arrive before its password finishes deriving.
        // Use the existing timer and deadline, sending nothing to the old group.
        if (!switching && (deferred || tries % 8 == 0)) {
            Publish(request, false, generation, host);
        }
        PostForLogin(login, std::chrono::milliseconds(250),
                     [login, pkt_id, room, ticket, request, tries, switching](auto&) {
                         AwaitSeat(login, pkt_id, room, ticket, request, tries - 1, switching);
                     });
    }
}

// ---- the game's own web services and the bells (127.0.0.1) ----------------------------------------
const char* const Apis[] = {
    "Login", "ServerTimeGet", "SyncCharaId", "NoticeNormalGet", "NoticeEmergencyGet", "UserAgreementGet",
    "BloodMessCreate", "BloodMessGetList", "BloodMessEvaluate", "BloodMessGetEvaluate", "BloodMessRemove",
    "BloodMessSearchAdd", "ChannelUpload", "ChannelShare", "ChannelSearch", "ChannelWordSearch",
    "ChannelGetDetailsInfo", "ChannelGetInfo", "ChannelRandomJoin", "ChannelAddMaterial",
    "ChannelAddMaterialCompleteNotify", "MessengerShellUpload", "MultiPlayNetError", "UserPropertiesMoveCount",
    "UserPropertiesMoveCountCheck", "SummonDataCreate", "SummonDataGetList", "SummonDataRemove",
    "SummonDataSummon", "ChairMessGetList", "ChairMessRespawnPointNotice", "TombMessCreate", "TombMessGetList",
    "DeathVisionGet", "TombMessRemove", "WanderingGhostCreate", "WanderingGhostGet"};
const std::pair<const char*, int> Numbered[] = {
    {"ReloadServerStatusInfoInterval", 600}, {"SummonDataCreateInterval", 5}, {"SummonDataGetListInterval", 5},
    {"SummonDataGetListGuardTimer", 0}, {"SummonDataGetListNomalCoopWaitCount", 0},
    {"SummonDataGetListCombinationInvasionWaitCount", 0}, {"SummonDataGetListNaturalEnemyWaitCountFixed", 0},
    {"SummonDataGetListAllAreaMethodWaitCount", 0}, {"SummonDataGetListGetCountPerSummonType", 10},
    {"SummonDataGetListGetMaxCount", 30}, {"SummonDataCreateNaturalEnemyPercentFixed", 0},
    {"SummonDataBloodMadHunterPercent", 0}, {"SummonDataGetListCoopGuardTimerClampTime", 0},
    {"SummonDataGetListInvationGuardTimerClampTime", 0}, {"SummonDataGetListCoopGuardTimerLimitationTimeRate", 0},
    {"SummonDataGetListCoopGuardTimerObserveTimeRate", 0}, {"SummonDataGetListInvationGuardTimerLimitationTimeRate", 0},
    {"SummonDataGetListInvationGuardTimerObserveTimeRate", 0}, {"SummonDataCoopMatchingLevelUpperAbs", 600},
    {"SummonDataCoopMatchingLevelUpperRel", 100}, {"SummonDataCoopMatchingLevelLowerAbs", 600},
    {"SummonDataCoopMatchingLevelLowerRel", 100}, {"TombMessGetListInterval", 600}, {"TombMessGetListGetCountPerArea", 0},
    {"TombMessGetListGetMaxCount", 0}, {"TombMessGetEvaluateInterval", 600}, {"BloodMessGetListInterval", 600},
    {"BloodMessGetListGetCountPerArea", 0}, {"BloodMessGetListGetMaxCount", 0}, {"BloodMessGetEvaluateInterval", 600},
    {"WanderingGhostCreateInterval", 600}, {"WanderingGhostGetInterval", 600}, {"WanderingGhostGetCountPerArea", 0},
    {"WanderingGhostGetMaxCount", 0}, {"ChairMessRespawnPointNoticeInterval", 600},
    {"ChairMessRespawnPointNoticeWaitTime", 600}, {"ChairMessGetListInterval", 600}, {"ChannelGetInfoInterval", 600},
    {"NoticeEmergencyGetInterval", 600}, {"MessengerShellUploadInterval", 600}, {"PlayLog", 0}};

std::string SsInfo(const std::string& base) {
    // <ss>0</ss>, then per sell region: every API's base address and the numbered settings. The
    // game Base64-decodes the file before it reads it.
    std::string out = "<ss>0</ss>";
    for (int i = 0; i < 7; ++i) {
        out += fmt::format("\n<gameurl{}>", i);
        for (const char* a : Apis) {
            out += fmt::format("<api_{}>{}</api_{}>", a, base, a);
        }
        out += fmt::format("</gameurl{}>", i);
        for (const auto& [k, v] : Numbered) {
            out += fmt::format("\n<{}{}>{}</{}{}>", k, i, v, k, i);
        }
    }
    return ToB64(reinterpret_cast<const u8*>(out.data()), out.size());
}

bool SameIfPresent(const json& req, const json& sign, const char* key) {
    return !req.contains(key) || req[key].is_null() || (sign.contains(key) && req[key] == sign[key]);
}

bool Matches(const json& req, const json& sign, bool any_area) {
    // (A seamless rejoin: the host's lamp may be one the guest has not lit, so he rings from his
    // nearest lit one; the summon loads him into the host's world wherever that is. The host's
    // search is the one that matters: his game looks for the guest's sign.)
    if (!SameIfPresent(req, sign, "SummonDataVersion") || !SameIfPresent(req, sign, "SummonMethod") ||
        (!any_area && (!SameIfPresent(req, sign, "AreaId") || !SameIfPresent(req, sign, "AreaRegionId"))) ||
        !SameIfPresent(req, sign, "ChannelId")) {
        return false;
    }
    if (req.contains("SummonTypeList") && req["SummonTypeList"].is_array() && !req["SummonTypeList"].empty()) {
        bool any = false;
        for (const auto& f : req["SummonTypeList"]) {
            any |= f.contains("SummonType") && sign.contains("SummonType") && f["SummonType"] == sign["SummonType"];
        }
        if (!any) {
            return false;
        }
    }
    // Dispatch already checked the Friends group or the specific returning partner.
    // SummonWord is a case-sensitive snapshot taken when the bell first rang. It
    // can also predate a live room change, so it cannot be a second group filter.
    // (No level range: the password already made these players friends. A rejoin skips the distance
    // too: the guest's sign stands at his own lamp, far from the host's.)
    if (!any_area && req.contains("DistanceThreshold") && req["DistanceThreshold"].is_number() && req.contains("PosX") &&
        sign.contains("PosX")) {
        const double d = req["DistanceThreshold"].get<double>();
        const double dx = req.value("PosX", 0.0) - sign.value("PosX", 0.0);
        const double dy = req.value("PosY", 0.0) - sign.value("PosY", 0.0);
        const double dz = req.value("PosZ", 0.0) - sign.value("PosZ", 0.0);
        if (dx * dx + dy * dy + dz * dz > d * d) {
            return false;
        }
    }
    return true;
}

// A sign as a search result: its response-side count (0x79 of the 224-byte data) says one is
// available (the native manager consumes one); as the summon broker does.
std::string ForSearch(const std::string& raw) {
    ordered_json o = ordered_json::parse(raw, nullptr, false);
    if (!o.is_object() || o.value("SummonDataVersion", 0) != 3 || !o.contains("SummonData") || !o["SummonData"].is_string()) {
        return raw;
    }
    std::vector<u8> data;
    if (!FromB64(o["SummonData"].get<std::string>(), data) || data.size() != 0xE0 || data[0x79] != 0) {
        return raw;
    }
    data[0x79] = 1;
    o["SummonData"] = ToB64(data.data(), data.size());
    return o.dump();
}

// A rejoin: the game reads the sign's place from its 224-byte data too (its candidate filter drops
// a sign of another area): there the map block at 0x58, the position at 0x5C/0x60/0x64 (floats)
// and the region at 0x6C become the searcher's.
void RejoinData(ordered_json& o, const json& req) {
    if (o.value("SummonDataVersion", 0) != 3 || !o.contains("SummonData") || !o["SummonData"].is_string() ||
        !req.contains("AreaId") || !req["AreaId"].is_number() || !req.contains("AreaRegionId") ||
        !req["AreaRegionId"].is_number()) {
        return;
    }
    std::vector<u8> data;
    if (!FromB64(o["SummonData"].get<std::string>(), data) || data.size() != 0xE0) {
        return;
    }
    const auto put_u32 = [&](size_t at, u32 v) { std::memcpy(data.data() + at, &v, sizeof(v)); };
    put_u32(0x58, static_cast<u32>(req["AreaId"].get<s64>()));
    put_u32(0x6C, static_cast<u32>(req["AreaRegionId"].get<s64>()));
    if (req.contains("PosX") && req["PosX"].is_number() && req.contains("PosY") && req["PosY"].is_number() &&
        req.contains("PosZ") && req["PosZ"].is_number()) {
        const float pos[3] = {req["PosX"].get<float>(), req["PosY"].get<float>(), req["PosZ"].get<float>()};
        std::memcpy(data.data() + 0x5C, pos, sizeof(pos));
    }
    o["SummonData"] = ToB64(data.data(), data.size());
}

std::string Summon(const std::string& route, const std::string& input) {
    const json req = json::parse(input, nullptr, false);
    if (!req.is_object()) {
        return R"({"ResKind":1,"MessageId":""})";
    }
    // Never cache or forward the old group's code when a ringing bell moves.
    // Preserve the game's field order and the empty-word form it already accepts.
    std::string sanitized;
    if ((route == "create" || route == "request") && req.contains("SummonWord")) {
        auto native = ordered_json::parse(input, nullptr, false);
        if (!native.is_object())
            return R"({"ResKind":1,"MessageId":""})";
        native["SummonWord"] = "";
        sanitized = native.dump();
    }
    const auto& body = sanitized.empty() ? input : sanitized;
    const std::string key = req.value("SessionId", "") + ":" + std::to_string(req.value("UserId", 0ll));
    if (route == "create") {
        std::string claim, bell;
        bool send = false;
        bool first_delivery = false;
        {
            std::lock_guard lock(g.mutex);
            // A delayed poll for the paused search must not send it to the old room.
            if (g.PausedSign() && g.my_sign_key == key && LeaseMs() < g.sign_refresh.expires)
                return R"({"ResKind":0,"MessageId":"SummonDataCreateResponse"})";
            const bool new_bell = g.my_sign_key != key || g.my_bell.empty();
            bool retry = false;
            if (!new_bell && !g.my_claim.empty()) {
                // Retry only if the game is still polling this bell. A pending seat or
                // room membership protects a real join, including long loading screens.
                const s64 now = LeaseMs();
                if (!g.claim_retry_ms) {
                    g.claim_retry_ms = now + ClaimRetryMs;
                    first_delivery = true;
                } else {
                    retry = now >= g.claim_retry_ms && !g.pending_join && !g.joined_room && !g.hosting;
                }
            }
            const bool fresh = new_bell || retry;
            if (fresh) {
                // Hosts hide claimed bells by ID. A new ID also rejects late copies of the old claim.
                ForgetSign();
                g.my_bell = g.me + "/" + std::to_string(++g.next_bell);
                StartGuestWindow();
                const auto field = [&](const char* k) {
                    return req.contains(k) && !req[k].is_null() ? req[k].dump() : std::string{"-"};
                };
                COOP_NOTE(LOG_INFO, "{} (area {} region {} channel {} type {})",
                          retry ? "summon timed out, advertising again" : "our sign is down",
                          field("AreaId"), field("AreaRegionId"), field("ChannelId"), field("SummonType"));
            }
            bell = g.my_bell;
            g.my_sign_key = key;
            claim = g.my_claim;
            send = claim.empty() && g.sign_refresh.Poll(body, LeaseMs());
        }
        if (send) {
            PublishSign(bell, body);
        }
        const ordered_json c = ordered_json::parse(claim, nullptr, false);
        if (c.is_object()) {
            ordered_json out;
            out["ResKind"] = 0;
            out["MessageId"] = "SummonDataCreateResponse";
            for (const auto& [k, v] : c.items()) {
                if (k != "ResKind" && k != "MessageId") {
                    out[k] = v;
                }
            }
            if (first_delivery) {
                COOP_NOTE(LOG_INFO, "the summon is delivered to our game");
            }
            return out.dump();
        }
        return R"({"ResKind":0,"MessageId":"SummonDataCreateResponse"})";
    }
    if (route == "get") {
        std::vector<std::pair<s64, std::string>> found;
        {
            std::lock_guard lock(g.mutex);
            if (g.Switching())
                return R"({"MessageId":"SummonDataGetListResponse","SummonDataList":[],"ResKind":0})";
            const s64 now = UnixMs();
            // (Read once: the match and the sign's shown place agree. A rejoin: our last partner's
            // sign only, another group's sign under the same password is not his.)
            // (Inside a Chalice Dungeon the rejoin keeps the game's area match, the same dungeon,
            // and takes our partner's sign only.)
            const bool rejoin = RejoinAnyArea();
            const u64 origin = g_rejoin_origin;
            // Friends summon each other from any area (the user, 2026-12-14: "friends should be able
            // to summon each other anywhere from any area"): every friend's sign is taken as if put
            // down where the searcher stands, as a rejoin's is. Not into or out of a Chalice Dungeon
            // (map 29): both must be in the same dungeon, so the game's area match stays there.
            // (AreaId carries the map in its top byte: 402718720 = 0x18010000, Central Yharnam m24.)
            const auto chalice = [](const json& o) {
                const json& a = o.contains("AreaId") ? o["AreaId"] : json();
                return a.is_number_integer() && (static_cast<u32>(a.get<long long>()) >> 24) == 29;
            };
            const bool any_area = rejoin ? !g_rejoin_same_area : !chalice(req);
            for (const auto& [k, s] : g.signs) {
                const bool sign_any_area = any_area && (rejoin || !chalice(s.obj));
                if (now - s.seen_ms < SignLifetimeMs && s.obj.value("UserId", 0ll) != req.value("UserId", -1ll) &&
                    s.obj.value("SessionId", "") != req.value("SessionId", "") && !s.claimed &&
                    (!s.recovery || (rejoin && s.recovery == origin)) &&
                    !OtherOwner(s.name, s.from, true) && (!rejoin || EligibleGuest(s.from, s.name, origin, now)) &&
                    Matches(req, s.obj, sign_any_area)) {
                    std::string shown = ForSearch(s.raw);
                    // (A friend's sign, a rejoin's too: as if put down in the searcher's own area and
                    // region and where he stands, so his game takes it wherever the guest rang.)
                    if (sign_any_area) {
                        ordered_json o = ordered_json::parse(shown, nullptr, false);
                        if (o.is_object()) {
                            for (const char* key : {"AreaId", "AreaRegionId", "PosX", "PosY", "PosZ"}) {
                                if (o.contains(key) && req.contains(key)) {
                                    o[key] = req[key];
                                }
                            }
                            RejoinData(o, req);
                            shown = o.dump();
                        }
                    }
                    found.emplace_back(s.seen_ms, std::move(shown));
                }
            }
            // (A rejoin's searches, every 10 s at most: what the game asked and what we hold.)
            static s64 told_ms = 0;
            if (rejoin && any_area && now - told_ms >= 10'000) {
                told_ms = now;
                std::string held;
                for (const auto& [k, s] : g.signs) {
                    held += fmt::format(" [{} area {} region {} type {} age {} s{} data {}]", s.obj.value("UserId", 0ll),
                                        s.obj.value("AreaId", -1ll), s.obj.value("AreaRegionId", -1ll),
                                        s.obj.value("SummonType", -1ll), (now - s.seen_ms) / 1000,
                                        s.claimed ? " claimed" : "", s.obj.value("SummonData", ""));
                }
                LOG_INFO(Lib_NpMatching2, "friends: rejoin search from area {} region {}: {} of {} sign(s) found:{}",
                         req.value("AreaId", -1ll), req.value("AreaRegionId", -1ll), found.size(),
                         g.signs.size(), held);
            }
        }
        std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        std::string out = R"({"SummonDataList":[)";
        const size_t max = static_cast<size_t>(std::max(0ll, req.value("GetMaxCount", 20ll)));
        for (size_t i = 0; i < found.size() && i < max; ++i) {
            out += (i ? "," : "") + found[i].second;
        }
        return out + R"(],"ResKind":0,"MessageId":"SummonDataGetListResponse"})";
    }
    if (route == "request") {
        std::string target, bell, recipient, guest_name;
        u32 generation{};
        {
            std::lock_guard lock(g.mutex);
            if (g.Switching())
                return R"({"ResKind":0,"MessageId":"SummonDataSummonResponse"})";
            for (const auto& [k, s] : g.signs) {
                if (req.contains("TargetUserId") && s.obj.value("UserId", -1ll) == req.value("TargetUserId", -2ll) &&
                    (!req.contains("TargetCharaId") || req["TargetCharaId"].is_null() ||
                     (s.obj.contains("CharaId") && s.obj["CharaId"] == req["TargetCharaId"]))) {
                    target = k;
                }
            }
            if (!target.empty()) {
                auto& sign = g.signs.at(target);
                // A search result can predate the start of this retry.
                if ((sign.recovery && (!RejoinAnyArea() || sign.recovery != g_rejoin_origin)) ||
                    OtherOwner(sign.name, sign.from) ||
                    (RejoinAnyArea() && !EligibleGuest(sign.from, sign.name, g_rejoin_origin, UnixMs()))) {
                    target.clear();
                } else {
                    sign.claimed = true;
                    recipient = sign.from;
                    guest_name = sign.name;
                    bell = sign.bell;
                    generation = g_keys_gen.load(std::memory_order_relaxed);
                    if (auto it = g.peers.find(sign.name); it != g.peers.end() &&
                        it->second.sender == sign.from) {
                        ArmSummon(it->second, bell, target);
                    } else if (sign.early) {
                        ReportWindow(*sign.early, "host missing peer");
                    }
                }
            }
        }
        if (!target.empty()) {
            json c = Here();
            c["kind"] = "claim";
            c["bell"] = bell;
            c["key"] = target;
            c["raw"] = body;
            {
                std::lock_guard lock(g.mutex);
                if (g.hosting) {
                    c["details"] = RoomBlob(); // (so the guest can join without waiting for it)
                }
            }
            // A password edit can move us to another room between retries.
            for (int i = 0; i < 3; ++i) {
                g_worker.Post(std::chrono::milliseconds(300 * i),
                              [c, generation, recipient] { Publish(c, false, generation, recipient); });
            }
            COOP_NOTE(LOG_INFO, "we summon {} (attempt {:016x})", guest_name, Probe::AttemptId(bell));
            {
                std::lock_guard lock(g.mutex);
                if (const auto s = g.signs.find(target); s != g.signs.end() && s->second.bell == bell &&
                    generation == g_keys_gen.load(std::memory_order_relaxed)) {
                    if (const auto it = g.peers.find(s->second.name);
                        it != g.peers.end() && it->second.sender == recipient) {
                        PunchTo(it->first, it->second, ProbeBurst::Summon, bell);
                    }
                }
            }
        } else {
            COOP_NOTE(LOG_WARNING, "the summoned sign is not known here");
        }
        return R"({"ResKind":0,"MessageId":"SummonDataSummonResponse"})";
    }
    if (route == "delete") {
        std::lock_guard lock(g.mutex);
        WithdrawSign();
        return R"({"ResKind":0,"MessageId":"SummonDataRemoveResponse"})";
    }
    return R"({"ResKind":0,"MessageId":"Response"})";
}

// ---- the game's Chalice Dungeon requests (see "Chalice Dungeons by glyph" above) ----------------
std::string IsoTime(s64 ms) {
    const std::time_t t = static_cast<std::time_t>(ms / 1000);
    char buf[32]{};
    std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%S", std::gmtime(&t));
    return buf;
}

s64 IntValue(const json& value, s64 fallback = 0) {
    if (value.is_number_integer() || value.is_number_unsigned()) {
        return value.get<s64>();
    }
    if (value.is_string()) {
        try {
            return std::stoll(value.get_ref<const std::string&>());
        } catch (...) {
        }
    }
    return fallback;
}

s64 IntIn(const json& j, const char* key, s64 fallback = 0) {
    const auto it = j.find(key);
    return it == j.end() ? fallback : IntValue(*it, fallback);
}

// Our own dungeon just made: not shared yet, as the game expects after its ritual.
s64 ShareLevel(const Dungeon& d, u32 me, s64 now) {
    return d.user == me && now - d.made_ms < 120'000 ? 0 : (d.share ? d.share : 1);
}

// One dungeon as the game lists it (the caller holds g_dungeon_mutex).
void WriteEntry(ordered_json& e, const Dungeon& d, u32 me, s64 now) {
    for (const auto& [k, v] : d.fields.items()) {
        e[k] = v;
    }
    e["ChannelId"] = d.id;
    e["DiscernmentWord"] = d.word;
    e["Status"] = 1;
    e["ShareLevel"] = ShareLevel(d, me, now);
    e["TurnoutLevel"] = 0;
    e["CreateUserId"] = d.user;
    e["CreateCharaId"] = d.user;
    e["CreateDate"] = IsoTime(d.made_ms);
    e["LastPlayDate"] = IsoTime(now);
    if (!d.form.empty()) {
        e["FormDataVersion"] = 0;
        e["FormData"] = d.form;
    }
}

ordered_json EntryOf(const Dungeon& d, u32 me, s64 now) {
    ordered_json e = ordered_json::object();
    WriteEntry(e, d, me, now);
    return e;
}

bool FilterMatches(const Dungeon& d, const json& req) {
    for (const char* f : {"HolyGrailTypeId", "RitualLevel", "SubFeatureFlag"}) {
        if (const auto it = req.find(f); it != req.end() && !it->is_null() &&
                                         IntIn(req, f) != IntIn(d.fields, f)) {
            return false;
        }
    }
    return true;
}

// A story (fixed) dungeon: nothing to share, the same entry for everyone.
Dungeon StoryDungeon(const json& req, u32 me, const std::string& name) {
    const std::string key = fmt::format("fixed:{}:{}:{}", IntIn(req, "HolyGrailTypeId"),
                                        IntIn(req, "RitualLevel"), IntIn(req, "SubFeatureFlag"));
    Dungeon d;
    d.id = (Fnv64(key) & ((1ull << 52) - 1)) | 1;
    d.word = GlyphOf(key);
    for (const char* f : {"HolyGrailTypeId", "RitualLevel", "SubFeatureFlag"}) {
        d.fields[f] = IntIn(req, f);
    }
    d.fields["FixedOrGeneral"] = 2;
    d.fields["WishMaterialList"] = json::array();
    d.user = me;
    d.owner = name;
    d.made_ms = UnixMs();
    return d;
}

// Noxde's community catalog (Nexus 121). Only fetch the public JSON, never
// the save editor. Verify the same fixed snapshot on download and on disk.
constexpr size_t CatalogBytes = 342333;
constexpr std::string_view CatalogSha =
    "242d5ad750efff726b3de52e5c0360e200c656f2821d753c830c4d8c9e2303c5";

bool VerifiedCatalog(const std::string& data) {
    std::array<u8, 32> digest{};
    return data.size() == CatalogBytes &&
           EVP_Digest(data.data(), data.size(), digest.data(), nullptr, EVP_sha256(), nullptr) == 1 &&
           Hex(digest.data(), digest.size()) == CatalogSha;
}

std::string ReadCatalog() {
    const auto path = Common::FS::GetUserPath(Common::FS::PathType::UserDir) / "community_glyphs.json";
    std::string data(CatalogBytes, '\0');
    {
        std::ifstream file(path, std::ios::binary);
        if (file.read(data.data(), CatalogBytes) && file.peek() == std::char_traits<char>::eof() &&
            VerifiedCatalog(data)) {
            return data;
        }
    }
    data.clear();
    httplib::Client client("https://gist.githubusercontent.com");
    client.set_connection_timeout(5);
    client.set_read_timeout(10);
    client.set_max_timeout(15000);
    client.set_payload_max_length(CatalogBytes);
    const auto result = client.Get(
        "/Noxde/a29f699f4175bf315d9bd4baeebefb66/raw/3c004d5182007bb045e41516ecad5daca5ba99b0/dungeons.json",
        [&](const char* bytes, size_t count) {
            if (count > CatalogBytes - data.size()) {
                return false;
            }
            data.append(bytes, count);
            return true;
        });
    if (!result || result->status != 200 || !VerifiedCatalog(data)) {
        return {};
    }
    // Concurrent instances never share a partially written file.
    auto temp = path;
    temp += "." + g.me + ".tmp";
    std::ofstream file(temp, std::ios::binary | std::ios::trunc);
    file.write(data.data(), data.size());
    file.close();
    std::error_code ec;
    if (file) {
        std::filesystem::rename(temp, path, ec);
    }
    if (!file || ec) {
        std::filesystem::remove(temp, ec);
        COOP_NOTE(LOG_WARNING, "community glyphs available for this session only (cache write failed)");
    }
    return data;
}

struct CommunitySlot {
    std::string word;
    Glyphs::Layout layout;
};
using Catalog = std::map<u64, CommunitySlot>;
Catalog g_catalog; // g_dungeon_mutex, separate from the player's 200 shared dungeons

bool CommunityGlyphsOn() {
    static const bool enabled = Setting("BBVR_FRIENDS_GLYPHS", "friends_glyphs") != "0";
    return enabled;
}

// A borrowed view, used only under g_dungeon_mutex. Status polls only need goods.
struct CommunityView {
    std::string_view word;
    u32 goods;
    const Glyphs::Layout* cached;
    const Glyphs::Catalog::Entry* builtin;
};

std::optional<CommunityView> FindCommunityLocked(u64 id) {
    if (!CommunityGlyphsOn()) {
        return std::nullopt;
    }
    if (const auto it = g_catalog.find(id); it != g_catalog.end()) {
        const auto& slot = it->second;
        return CommunityView{slot.word, slot.layout.goods, &slot.layout, nullptr};
    }
    using namespace Glyphs::Catalog;
    const auto it = std::lower_bound(std::begin(Entries), std::end(Entries), id,
        [](const Entry& entry, u64 key) { return CommunityId(entry.word) < key; });
    if (it == std::end(Entries) || CommunityId(it->word) != id) {
        return std::nullopt;
    }
    return CommunityView{it->word, Patterns[it->pattern].goods, nullptr, it};
}

// Emit the same little-endian v4 layout as Glyphs::Convert, only on demand.
Glyphs::Layout ExpandLayout(const Glyphs::Catalog::Entry& entry) {
    const auto& pattern = Glyphs::Catalog::Patterns[entry.pattern];
    Glyphs::Layout layout;
    layout.goods = pattern.goods;
    const auto put = [&](size_t offset, u32 value) {
        for (size_t i = 0; i < 4; ++i) {
            layout.form[offset + i] = static_cast<u8>(value >> (8 * i));
        }
    };
    put(0, 4);
    put(4, layout.form.size());
    put(8, (u32{pattern.area} << 16) | entry.room);
    put(12, pattern.goods);
    for (size_t i = 0; i < pattern.features.size(); ++i) {
        put(16 + 4 * i, pattern.features[i]);
    }
    return layout;
}

// Invoked once on the startup worker after the relay threads are running.
// The verified snapshot contains arrays of 124 strings like "0x1d".
void LoadCommunityGlyphs() {
    try {
        const auto data = ReadCatalog();
        if (data.empty()) {
            COOP_NOTE(LOG_WARNING, "community glyphs: built-in only (download or checksum failed)");
            return;
        }
        const json root = json::parse(data);
        Catalog catalog;
        for (const char* category : {"farming", "equipment", "bloodgems"}) {
            for (const auto& row : root.at(category)) {
                auto word = Lower(row.at("glyph").get<std::string>());
                // Exact corrections in this checksum-pinned source only. Never
                // fuzzy-match a player's search or modify a friend's glyph.
                if (word == "ppqz5ah27") {
                    word = "ppqzah27";
                } else if (word == "ahg368eit") {
                    word = "ahg38eit";
                }
                const auto& bytes = row.at("bytes");
                std::array<u8, 124> record{};
                if (!Glyphs::ValidWord(word) || bytes.size() != record.size()) {
                    continue;
                }
                for (size_t i = 0; i < record.size(); ++i) {
                    const auto& hex = bytes.at(i).get_ref<const std::string&>();
                    if (!Glyphs::DecodeByte(hex, record[i])) {
                        return;
                    }
                }
                if (auto layout = Glyphs::Convert(record)) {
                    catalog.try_emplace(CommunityId(word), CommunitySlot{word, *layout});
                }
            }
        }
        const auto size = catalog.size() + std::size(Glyphs::Catalog::Entries);
        {
            std::lock_guard lock(g_dungeon_mutex);
            g_catalog = std::move(catalog);
        }
        g_dungeon_ready.notify_all();
        COOP_NOTE(LOG_INFO, "community glyphs: {} layouts loaded, item availability checked at search", size);
    } catch (const std::exception&) {
        COOP_NOTE(LOG_WARNING, "community glyphs: built-in only (catalog load failed)");
    }
}

// Build only the requested answer. No save writes, public advertisements,
// random joins or copying the catalog into friends_dungeons.json.
Dungeon CommunityDungeonLocked(u64 id, const CommunityView& slot) {
    Dungeon d;
    d.id = id;
    d.word = slot.word;
    d.owner = "Community";
    d.made_ms = UnixMs();
    if (slot.cached) {
        d.form = ToB64(slot.cached->form.data(), slot.cached->form.size());
    } else {
        const auto layout = ExpandLayout(*slot.builtin);
        d.form = ToB64(layout.form.data(), layout.form.size());
    }
    // Imported layouts have no server-side ritual data. Use the neutral
    // channel metadata, including for false-depth dungeons.
    d.fields = {{"FixedOrGeneral", 0}, {"HolyGrailTypeId", 0},
                {"RitualLevel", 0}, {"SubFeatureFlag", 0},
                {"WishMaterialList", json::array()}};
    return d;
}

std::optional<Dungeon> LookupGlyph(const std::string& word, const std::string& name) {
    using namespace std::chrono_literals;
    if (word.size() != 8 && word.size() != 4) {
        return std::nullopt;
    }
    std::unique_lock lock(g_dungeon_mutex);
    LoadDungeonsLocked();
    std::optional<Dungeon> found;
    // A known catalog entry with missing local items is a definitive refusal.
    // A friend's answer cannot install the missing item on this machine.
    const auto resolved = [&] {
        for (const auto& [id, d] : g_dungeons) {
            if (d.word == word && !d.form.empty()) {
                found = d;
                return true;
            }
        }
        const auto id = CommunityId(word);
        const auto slot = FindCommunityLocked(id);
        if (!slot || slot->word != word) {
            return false;
        }
        if (Glyphs::Available(word, slot->goods)) {
            found = CommunityDungeonLocked(id, *slot);
        }
        return true;
    };
    if (resolved()) {
        return found;
    }
    if (word.size() == 4 || !Enabled() || g_relays.empty()) {
        return std::nullopt; // (no password: no friends to ask, no 8 s wait)
    }
    const auto start = Clock::now();
    auto deadline = start + 4s;
    bool asked_again = false;
    auto ask = [&](bool compact) {
        lock.unlock();
        Publish({{"kind", "dungeon_ask"}, {"name", name}, {"word", word}, {"compact", compact}});
        lock.lock();
    };
    ask(MqttConnected());
    for (;;) {
        if (g_dungeon_ready.wait_until(lock, deadline, resolved)) {
            return found;
        }
        const auto now = Clock::now();
        auto last_piece = Clock::time_point::min();
        for (const auto& [key, p] : g_pieces) {
            if (p.head.is_object() && p.head.value("word", "") == word) {
                last_piece = std::max(last_piece, p.last_piece);
            }
        }
        if (now >= start + 100s) {
            return std::nullopt;
        }
        if (last_piece > now - 8s) {
            deadline = std::min(start + 100s, last_piece + 8s);
        } else if (!asked_again) {
            asked_again = true;
            ask(false); // Retry over either relay when there is no progressing transfer.
            deadline = std::min(start + 100s, now + 4s);
        } else {
            return std::nullopt;
        }
    }
}

void ChannelApi(const std::string& res, const json& req, ordered_json& out) {
    if constexpr (Common::Log::Enabled) {
        json shown = req;
        if (shown.contains("FormData")) {
            shown["FormData"] = fmt::format("({} characters)", req.value("FormData", "").size());
        }
        LOG_INFO(Lib_NpMatching2, "friends: the game asks {}", shown.dump());
    }
    u32 me = 0;
    std::string name;
    {
        std::lock_guard lock(g.mutex);
        me = g.game_user;
        name = g.name;
    }
    const s64 now = UnixMs();
    if (res == "ChannelUploadResponse") {
        // A dungeon the player made: its glyph, and the friends get it.
        const std::string form = req.value("FormData", "");
        const bool story = IntIn(req, "FixedOrGeneral") == 2;
        if (!story && (form.empty() || form.size() > MaxDungeonBytes)) {
            out["ResKind"] = 1;
            return;
        }
        Dungeon d = story ? StoryDungeon(req, me, name) : Dungeon{};
        if (!story) {
            const std::string key = "form:" + form;
            d.id = (Fnv64(key) & ((1ull << 52) - 1)) | 1;
            d.word = GlyphOf(key);
            // Every field the game sent about its dungeon (UnlockFlagList, CharaId, ... besides the
            // chalice), given back as it came; not the request's own (MessageId, the session).
            for (const auto& [k, v] : req.items()) {
                if (k != "MessageId" && k != "SessionId" && k != "UserId" && k != "FormData") {
                    d.fields[k] = v;
                }
            }
            if (!d.fields.contains("WishMaterialList")) {
                d.fields["WishMaterialList"] = json::array();
            }
            d.form = form;
            d.user = me;
            d.owner = name;
            d.made_ms = now;
        }
        Dungeon kept;
        {
            std::lock_guard lock(g_dungeon_mutex);
            Dungeon& k = KeepDungeonLocked(d);
            if (k.user == me) {
                k.made_ms = now; // (a ritual again: "just made" again, as the game expects)
            }
            kept = k;
            if (!story) {
                g_dungeon_ready.notify_all();
                SaveDungeonsLocked();
            }
        }
        out["ChannelId"] = kept.id;
        out["DiscernmentWord"] = kept.word;
        LOG_INFO(Lib_NpMatching2, "friends: our dungeon has glyph {} ({} bytes of layout)", kept.word, kept.form.size());
        if (!story) {
            SendDungeon(std::move(kept));
        }
        return;
    }
    if (res == "ChannelWordSearchResponse") {
        // A glyph typed in: known here, or asked of the friends (whoever has it answers).
        const std::string word = Lower(req.value("SearchWord", ""));
        const auto d = LookupGlyph(word, name);
        if (!d) {
            LOG_INFO(Lib_NpMatching2, "friends: glyph {} is unavailable", word);
            out["ResKind"] = NoChannel;
            return;
        }
        LOG_INFO(Lib_NpMatching2, "friends: glyph {}: {}'s dungeon", word, d->owner);
        std::lock_guard lock(g_dungeon_mutex);
        WriteEntry(out, *d, me, now);
        return;
    }
    out["ChannelInfoList"] = ordered_json::array();
    out["ChannelList"] = ordered_json::array();
    out["LostChannelIdList"] = ordered_json::array();
    std::lock_guard lock(g_dungeon_mutex);
    LoadDungeonsLocked();
    if (res == "ChannelSearchResponse") {
        bool story = false;
        if (const auto it = req.find("FixedOrGeneralList"); it != req.end() && it->is_array()) {
            for (const auto& f : *it) {
                story = story || IntIn(f, "FixedOrGeneral") == 2;
            }
        }
        if (story) {
            Dungeon& d = KeepDungeonLocked(StoryDungeon(req, me, name));
            d.made_ms = now;
            out["ChannelList"].push_back(EntryOf(d, me, now));
            return;
        }
        const s64 most = std::clamp<s64>(IntIn(req, "GetCount", 10), 1, 32);
        std::vector<const Dungeon*> found;
        for (const auto& [id, d] : g_dungeons) {
            if (d.user != me && !d.form.empty() && FilterMatches(d, req)) {
                found.push_back(&d);
            }
        }
        std::sort(found.begin(), found.end(), [](const Dungeon* a, const Dungeon* b) { return a->made_ms > b->made_ms; });
        for (const Dungeon* d : found) {
            if (static_cast<s64>(out["ChannelList"].size()) >= most) {
                break;
            }
            out["ChannelList"].push_back(EntryOf(*d, me, now));
        }
    } else if (res == "ChannelRandomJoinResponse") {
        const Dungeon* best = nullptr;
        for (const auto& [id, d] : g_dungeons) {
            if (d.user != me && !d.form.empty() && (!best || d.made_ms > best->made_ms)) {
                best = &d;
            }
        }
        if (!best) {
            out["ResKind"] = NoChannel;
            return;
        }
        WriteEntry(out, *best, me, now);
    } else if (res == "ChannelGetDetailsInfoResponse" || res == "ChannelGetInfoResponse") {
        const bool details = res == "ChannelGetDetailsInfoResponse";
        if (const auto ids = req.find("ChannelIdList"); ids != req.end() && ids->is_array()) {
            for (const auto& entry : *ids) {
                const u64 id = static_cast<u64>(entry.is_object() ? IntIn(entry, "ChannelId")
                                                                  : IntValue(entry));
                // Status polls need no layout, ritual fields, timestamps or base64.
                // A shared layout alone can be 1 MiB. Only materialize it for details.
                s64 share = 1;
                if (CommunityChannel(id)) {
                    const auto slot = FindCommunityLocked(id);
                    if (!slot || !Glyphs::Available(slot->word, slot->goods)) {
                        continue; // Never mark a saved community altar lost.
                    }
                    if (details) {
                        out["ChannelList"].push_back(EntryOf(CommunityDungeonLocked(id, *slot), me, now));
                        continue;
                    }
                } else if (const auto it = g_dungeons.find(id); it != g_dungeons.end()) {
                    if (details) {
                        out["ChannelList"].push_back(EntryOf(it->second, me, now));
                        continue;
                    }
                    share = ShareLevel(it->second, me, now);
                } else {
                    out["LostChannelIdList"].push_back(id);
                    continue;
                }
                out["ChannelInfoList"].push_back({{"ChannelId", id}, {"Status", 1},
                                                  {"ShareLevel", share}, {"TurnoutLevel", 0}});
            }
        }
    } else if (res == "ChannelShareResponse") {
        if (const auto it = g_dungeons.find(static_cast<u64>(IntIn(req, "ChannelId")));
            it != g_dungeons.end() && it->second.user == me) {
            it->second.share = IntIn(req, "ShareLevel", 1);
            SaveDungeonsLocked();
        }
    } else if (res == "ChannelAddMaterialResponse") {
        out["CompleteFlag"] = 0;
    }
}

std::string GameApi(const json& req) {
    const std::string name = req.value("MessageId", "");
    const std::string res = name.size() > 7 && name.ends_with("Request") ? name.substr(0, name.size() - 7) + "Response" : "Response";
    ordered_json out;
    out["ResKind"] = 0;
    out["MessageId"] = res;
    if (res == "LoginResponse") {
        std::lock_guard lock(g.mutex);
        out["UserId"] = g.game_user;
        out["UserStatus"] = 0;
        out["LanguageId"] = req.value("LanguageId", 0);
        out["SessionId"] = g.session;
        out["ServerVersion"] = req.value("ApplicationVersion", 9);
        out["WarningMessage"] = "";
    } else if (res == "ServerTimeGetResponse") {
        const std::time_t now = std::time(nullptr);
        char buf[32]{};
        std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%S", std::gmtime(&now));
        out["CheckTime"] = buf;
    } else if (res == "SyncCharaIdResponse") {
        ordered_json ids = ordered_json::array();
        std::lock_guard lock(g.mutex);
        for (int i = 0; i < req.value("CharaIdNum", 0); ++i) {
            ids.push_back({{"PublishCharaId", ++g.next_chara}});
        }
        out["PublishCharacterIdList"] = ids;
        out["CompleteFlag"] = 1;
    } else if (res == "NoticeNormalGetResponse" || res == "NoticeEmergencyGetResponse") {
        out["NoticeList"] = ordered_json::array();
    } else if (res == "UserAgreementGetResponse") {
        out["UserAgreementID"] = 0;
        out["UserAgreementText"] = "";
    } else if (res == "BloodMessSearchAddResponse" || res == "BloodMessGetEvaluateResponse") {
        // (Both lists, or the title screen says it failed to record note search information.)
        out["LostBloodMessIdList"] = ordered_json::array();
        out["BloodMessEvaluationList"] = ordered_json::array();
    } else if (res == "BloodMessGetListResponse") {
        out["BloodMessList"] = ordered_json::array();
        out["LostBloodMessIdList"] = ordered_json::array();
    } else if (res == "TombMessGetListResponse") {
        out["TombMessList"] = ordered_json::array();
    } else if (res == "WanderingGhostGetResponse") {
        out["WanderingGhostList"] = ordered_json::array();
    } else if (res == "ChairMessGetListResponse") {
        out["ChairMessList"] = ordered_json::array();
        out["ChairMessCount"] = 0;
    } else if (res.starts_with("Channel")) {
        ChannelApi(res, req, out);
    }
    return out.dump();
}

httplib::Server g_server;

void Serve(const httplib::Request& rq, httplib::Response& rs) {
    const std::string& path = rq.path;
    if (path.ends_with("ss.info")) {
        rs.set_content(SsInfo(g.service_base), "text/plain");
        return;
    }
    if (const auto at = path.find("/summon_messenger/"); at != std::string::npos) {
        rs.set_content(Summon(path.substr(at + 18), rq.body), "application/json");
        return;
    }
    const json req = json::parse(rq.body, nullptr, false);
    if (req.is_object() && req.contains("MessageId")) {
        rs.set_content(GameApi(req), "application/json");
        return;
    }
    // The NP web API (friend list, block list, feed, ...): nothing, every time.
    rs.set_content(R"({"start":0,"size":0,"totalResults":0,"friendList":[],"blockList":[],"friends":[],"blocks":[]})",
                   "application/json");
}

std::optional<GuestRoutes> JoinedEndpoint(const std::string& name, const Peer* direct = nullptr) {
    if (!g.joined_room || !g.joined_delivered)
        return std::nullopt;
    const auto room = g.rooms.find(g.joined_room);
    if (room == g.rooms.end() || room->second.sender != g.host_from ||
        room->second.owner != g.joined_host || room->second.revision != g.joined_revision)
        return std::nullopt;
    // A direct announcement must belong to the process that both our
    // delivered seat and the latest host roster identify as this guest.
    if (direct) {
        const auto bound = g.joined_owners.find(name);
        const auto current = room->second.owners.find(name);
        if (bound == g.joined_owners.end() || bound->second.sender != direct->sender ||
            current == room->second.owners.end() || current->second.sender != direct->sender)
            return std::nullopt;
    }
    for (const auto& m : room->second.details.members()) {
        const auto id = m.member_id();
        if (!id || (direct && id == 1) || id >= g.joined_members.size() ||
            id == g.joined_member || m.npid() != name ||
            g.joined_members[id].name != name || g.joined_members[id].joined_at != m.join_date())
            continue;
        in_addr ip{};
        if (m.port() < 1024 || m.port() > 65535 || m.addr().size() > 15 ||
            m.addr().find('\0') != std::string::npos ||
            inet_pton(AF_INET, m.addr().c_str(), &ip) != 1 || !ip.s_addr)
            continue;
        auto& seat = g.joined_members[id];
        auto routes = SelectGuestRoutes(m, room->second.owners, &seat);
        routes.seat = &seat;
        if (routes.confirmed && PublicGuestAddress(routes.selected.address)) {
            const auto owner = room->second.owners.find(name);
            routes.advertised_port = GuestOnLan(m) && owner != room->second.owners.end()
                                         ? owner->second.port : static_cast<u16>(m.port());
        }
        return routes;
    }
    return std::nullopt;
}

// A LAN-only ad can outlive the STUN update that the host received. Use
// the same confirmed route for lookup, incoming checks and outgoing retries.
// Never copy room metadata into discovery or override a working direct ad.
std::optional<GuestRoutes> GuestFallback(const std::string& name, const Peer* peer) {
    if (!peer)
        return JoinedEndpoint(name);
    if (g.route.pub.empty() || g.joined_owners.empty() ||
        peer->sender == g.host_from)
        return std::nullopt;
    const auto guest = JoinedEndpoint(name, peer);
    if (!guest)
        return std::nullopt;
    if (!peer->pub.empty()) {
        // An announcement alone cannot supersede a completed room handshake.
        // Fellow guests have no summon bell to trigger direct shared-IP probes.
        if (guest->confirmed && (guest->selected.address == peer->pub ||
                                 guest->selected.Matches(peer->lan, htons(peer->lan_port))))
            return guest;
        if (peer->pub != g.route.pub || !guest->probe_shared ||
            peer->route.SharedWan(LeaseMs()))
            return std::nullopt;
    }
    if (const auto* lan = guest->SharedLan()) {
        // A LAN-only announcement may still be present. Do not substitute
        // another local endpoint while switching to the confirmed route.
        if (lan->address != peer->lan || lan->port != peer->lan_port)
            return std::nullopt;
    } else if (!RemoteAddress(guest->selected.address, guest->selected.port)) {
        return std::nullopt;
    }
    return guest;
}

#ifdef BBVR_UDP_RELAY
// A password change drops discovery for the other guest. Continue only
// if both our delivered roster and the current host still name that process.
// GameRoutes also requires an existing ticket for this exact pair of seats.
const std::string* GuestRelaySender(const std::string& name) {
    const auto owner = g.joined_owners.find(name);
    const auto room = g.rooms.find(g.joined_room);
    if (owner == g.joined_owners.end() || room == g.rooms.end())
        return nullptr;
    const auto& current = room->second.owners;
    const auto it = current.find(name);
    const auto& sender = owner->second.sender;
    return it != current.end() && it->second.sender == sender ? &sender : nullptr;
}

// The discovery worker owns publication. No file access, crypto, socket calls
// or waits for the receiver under the Friends lock. A sign alone is insufficient.
void RefreshUdpRelay() {
    auto& routes = Net::UdpRelay::game_routes;
    const auto& config = routes.Config();
    const auto wall = Net::UdpRelay::WallSeconds();
    std::array<Net::UdpRelay::Candidate, Net::UdpRelay::MaxPartners> candidates{};
    bool wrong_name = false;
    {
        std::lock_guard lock(g.mutex);
        const auto now = LeaseMs();
        wrong_name = !config.Auto() && g.login && g.name != config.owner;
        const bool eligible = g.login && !wrong_name && wall < config.expires;
        if (eligible && config.Auto()) {
            // Keep existing slot ownership through roster gaps. Replace a name
            // only for another accepted bell or a host-confirmed guest.
            const auto current = [&](const std::string& name, const Peer* peer) {
                if (peer && (!peer->supports_relay || peer->sender.size() != 16))
                    return false;
                if (peer && !peer->back.bell.empty() && (HasCurrentBell(*peer, now) || LivePeer(*peer)))
                    return true;
                return g.joined_room && JoinedEndpoint(name, peer).has_value() &&
                       (peer || GuestRelaySender(name));
            };
            const auto assigned = [&](const std::string& name) {
                for (size_t i = 0; i < candidates.size(); ++i) {
                    if (routes.Partner(i) == name)
                        return true;
                }
                return false;
            };
            for (size_t i = 0; i < candidates.size(); ++i) {
                const auto& name = routes.Partner(i);
                if (!name.empty() && current(name, FindPeer(name)))
                    continue;
                for (const auto& [next, peer] : g.peers) {
                    if (!assigned(next) && current(next, &peer)) {
                        routes.Assign(i, next);
                        break;
                    }
                }
            }
        }
        for (size_t i = 0; eligible && i < candidates.size(); ++i) {
            const auto& name = routes.Partner(i);
            if (name.empty())
                continue;
            const auto* p = FindPeer(name);
            if (p && (!p->supports_relay || p->sender.size() != 16))
                continue;
            auto [ip, port] = p ? Reach(*p) : std::pair<std::string, u16>{};
            const auto* sender = p ? &p->sender : nullptr;
            std::string scope;
            if (p && !p->back.bell.empty() && (HasCurrentBell(*p, now) || LivePeer(*p))) {
                scope = "bell/" + p->back.bell;
            } else if (const auto roster = JoinedEndpoint(name, p);
                       roster && roster->seat && g.joined_member < g.joined_members.size()) {
                if (!p)
                    sender = GuestRelaySender(name);
                if (!sender || sender->size() != 16 || *sender == g.host_from)
                    continue;
                // Two guests share the same current roster, but no private bell.
                const auto mine = g.joined_members[g.joined_member].joined_at;
                const auto theirs = roster->seat->joined_at;
                if (!mine || !theirs)
                    continue;
                scope = fmt::format("room/{}/{}/{}/{}", g.host_from, g.joined_room,
                                    std::min(mine, theirs), std::max(mine, theirs));
                if (!p) {
                    ip = roster->selected.address;
                    port = static_cast<u16>(roster->selected.port);
                } else if (const auto member = GuestFallback(name, p)) {
                    ip = member->selected.address;
                    port = static_cast<u16>(member->selected.port);
                }
            } else {
                continue;
            }
            in_addr addr{};
            if (port < 1024 || inet_pton(AF_INET, ip.c_str(), &addr) != 1 ||
                Net::Direct::Virtual(addr.s_addr))
                continue;
            candidates[i] = {{addr.s_addr, htons(port)}, g.me, *sender, std::move(scope),
                             routes.Revision(i), !p, p ? p->relay_public : Net::UdpRelay::Key{}};
        }
    }
    if (std::any_of(candidates.begin(), candidates.end(), [](const auto& c) { return c.peer.ip != 0; }))
        LocateRelay();
    routes.Update(std::move(candidates), wall);
    // Only the heartbeat worker logs transitions. Never log inside Send/Receive.
    static bool mismatch = false;
    if (wrong_name && !mismatch)
        COOP_NOTE(LOG_WARNING, "private UDP relay disabled: Friends name differs from invitation");
    mismatch = wrong_name;
    static std::array<bool, Net::UdpRelay::MaxPartners> selected{};
    for (size_t i = 0; i < selected.size(); ++i) {
        const bool active = routes.Selected(i);
        if (selected[i] != active) {
            selected[i] = active;
            COOP_NOTE(LOG_INFO, "{} UDP relay {} for {}", config.Auto() ? "automatic" : "private",
                      active ? "active" : "inactive", routes.Partner(i));
        }
    }
    // Asked for 30 s and never up (each side must get in): said once per try, where the notes
    // were silent.
    static std::array<bool, Net::UdpRelay::MaxPartners> silent{};
    for (size_t i = 0; i < silent.size(); ++i) {
        const bool quiet = routes.Unanswered(i);
        if (silent[i] != quiet) {
            silent[i] = quiet;
            if (quiet)
                COOP_NOTE(LOG_WARNING,
                          "{} UDP relay did not come up in 30 s for {} (blocked on the way, relay "
                          "full, or a PC's clock is wrong)",
                          config.Auto() ? "automatic" : "private", routes.Partner(i));
        }
    }
}
#endif

// Fellow guests never ring a bell for one another. Allow an unanswered
// connection to leave its exact LAN endpoint only while both seats are live.
bool CanRetryGuest(const std::string& name, const Peer& peer, const std::string& current, u16 port_nbo) {
    return g.login && !g.joined_owners.empty() && peer.sender != g.host_from &&
           current == peer.lan && ntohs(port_nbo) == peer.lan_port &&
           GuestLanEndpoint(current, peer.lan_port) && UnixMs() - peer.seen_ms <= RoomLeaseMs &&
           peer.pub_port >= 1024 && PublicGuestAddress(peer.pub) && JoinedEndpoint(name, &peer).has_value();
}

// The in-game VR page's values (its Co-op tab): vr.ini's, and the page's changes this run.
std::mutex g_page_mutex;
std::map<std::string, std::string> g_page;

} // namespace

bool KnownSignalSource(const std::string& name, u32 addr_nbo, u16 port_nbo) {
    // Never wait on relay work while holding the signaling lock. Initial packets retry.
    std::unique_lock lock(g.mutex, std::try_to_lock);
    if (!lock || !g.login || !addr_nbo || !port_nbo) {
        if (!lock) {
            ++g.mutex.missed_source;
            Net::Trace::Note("source lock busy");
        }
        return false;
    }
    auto* peer = FindPeer(name);
    if (const auto member = GuestFallback(name, peer)) {
        const auto ip = Dotted(addr_nbo);
        return member->selected.Matches(ip, port_nbo) ||
               (member->VerifiedReplacement() && ip == member->selected.address &&
                port_nbo == htons(member->advertised_port)) ||
               (member->verified_lan && member->other->Matches(ip, port_nbo));
    }
    if (!peer) {
        Net::Trace::Note("unknown signaling peer");
        return false;
    }
    auto& p = *peer;
    const auto now = LeaseMs();
    const bool direct = p.direct.route &&
                        p.direct.route->logical == Check::Endpoint{addr_nbo, port_nbo};
    const auto ip = Dotted(addr_nbo);
    const bool stale = UnixMs() - p.seen_ms > 120'000;
    if (stale || (!direct && !p.route.Allows(now, ip, ntohs(port_nbo), g.route.pub,
                                             p.pub, p.pub_port, p.lan, p.lan_port))) {
        if (stale)
            ++p.stale_source;
        else if (ip == p.pub || ip == p.lan)
            ++p.wrong_port;
        else
            ++p.wrong_ip;
        Net::Trace::Note(stale ? "signaling source stale" :
                         ip == p.pub || ip == p.lan ? "signaling port mismatch" : "signaling IP mismatch");
        ++p.rejected_sources;
        return false;
    }
    ++p.accepted_sources;
    Net::Trace::Note(direct ? "verified route accepted" : "signaling source accepted");
    if (!p.back.contacted && !p.back.bell.empty()) {
        p.back.Contact(g.mapped_until > now && ActiveSummon(p, now, false));
        if (p.back.mapping == Probe::ReturnPath::Mapping::Linked)
            g.mapping_changed.notify_all();
    }
    return true;
}

u16 RetryPort(const std::string& name, u32& addr_nbo, u16 port_nbo, unsigned& attempt, s32 connection) {
    std::unique_lock lock(g.mutex, std::try_to_lock);
    if (!lock) {
        ++g.mutex.missed_retry;
        Net::Trace::Note("retry lock busy");
        return 0;
    }
    auto* peer = FindPeer(name);
    if (const auto guest = GuestFallback(name, peer)) {
        if (!g.login || g.route.pub.empty() || g.joined_owners.empty() || !guest->seat)
            return 0;
        const auto current = Dotted(addr_nbo);
        const auto* target = &guest->selected;
        // Only the exact unanswered destination may change, in either direction.
        // Leave a primary retry between the two alternate slots.
        if (connection && guest->VerifiedReplacement() && attempt % 4 == 1 &&
            guest->selected.Matches(current, port_nbo))
            return htons(guest->advertised_port);
        if (guest->verified_lan && connection && attempt % 4 == 3 &&
            guest->selected.Matches(current, port_nbo)) {
            // Only the WAN winner may try both paths. A LAN winner sticks
            // to LAN, so crossing activation requests cannot swap routes.
            target = &*guest->other;
        } else if (guest->probe_shared && guest->other && !connection && attempt % 4 == 3 &&
                   guest->selected.Matches(current, port_nbo)) {
            // Use an existing Matching2 retry to challenge the public route.
            // Signaling stays on LAN until the peer echoes this seat's nonce.
            target = &*guest->other;
        } else {
            const auto& seat = *guest->seat;
            const bool previous = port_nbo && seat.previous_addr_nbo == addr_nbo &&
                                  seat.previous_port_nbo == port_nbo;
            const bool advertised = guest->advertised_port && current == target->address &&
                                    guest->advertised_port == ntohs(port_nbo);
            const bool local = peer && peer->lan_port == ntohs(port_nbo) && peer->lan == current &&
                               GuestLanEndpoint(peer->lan, peer->lan_port);
            if (target->Matches(current, port_nbo) ||
                (!previous && !advertised && !local &&
                 (!guest->other || !guest->other->Matches(current, port_nbo))))
                return 0;
        }
        in_addr to{};
        if (inet_pton(AF_INET, target->address.c_str(), &to) != 1)
            return 0;
        addr_nbo = to.s_addr;
        if (target == &guest->selected && !guest->VerifiedReplacement())
            attempt = 0;
        return htons(static_cast<u16>(target->port));
    }
    // Only an unanswered native activation can start the host's fallback.
    // Guest-to-guest Matching2 retries have no signaling connection ID.
    if (peer && connection && attempt >= 2 && !peer->back.sign_key.empty() &&
        !peer->back.contacted && CanCheck(*peer, LeaseMs())) {
        const auto current = Dotted(addr_nbo);
        if (current == peer->pub || current == peer->lan ||
            addr_nbo == Net::Direct::VirtualAddress(peer->sender))
            peer->direct.unanswered = true;
    }
    if (peer && peer->direct.route && g.login) {
        const auto& logical = peer->direct.route->logical;
        if (addr_nbo == logical.ip || addr_nbo == Net::Direct::VirtualAddress(peer->sender) ||
            Dotted(addr_nbo) == peer->lan ||
            Dotted(addr_nbo) == peer->pub) {
            addr_nbo = logical.ip;
            return logical.port;
        }
        return 0;
    }
    if (!peer || peer->pub.empty() || g.route.pub.empty())
        return 0;
    auto& p = *peer;
    const auto current = Dotted(addr_nbo);
    const auto now = LeaseMs();
    const bool initial = addr_nbo && addr_nbo == p.back.initial_lan;
    if (p.pub == g.route.pub) {
        if (current != p.lan && current != p.pub &&
            !(initial && g.login && HasCurrentBell(p, now)))
            return 0;
        const auto [ip, port] = Reach(p, attempt);
        in_addr to{};
        if (!port || inet_pton(AF_INET, ip.c_str(), &to) != 1 || !to.s_addr)
            return 0;
        addr_nbo = to.s_addr;
        return htons(port);
    }
    if (current != p.pub) {
        // We may have received only a LAN address when this summon began.
        // Keep bell authorization separate from a guest-to-guest retry.
        in_addr to{};
        if ((!initial && current != p.lan) || p.back.contacted ||
            (!ActiveSummon(p, now, false) && !CanRetryGuest(name, p, current, port_nbo)) ||
            inet_pton(AF_INET, p.pub.c_str(), &to) != 1)
            return 0;
        addr_nbo = to.s_addr;
        // This is the first direct internet attempt. Earlier LAN retries
        // must not trigger an immediate return invitation or router lease.
        attempt = 0;
    }
    if (!connection)
        return htons(p.route.Destination(now, p.pub_port, attempt));
    // First give the direct path 1.5 s. Queue at most one small encrypted
    // request per summon, off the signaling thread. Normal retries continue.
    if (attempt >= 3 && attempt <= 6 && !p.back.connection && ActiveSummon(p, now)) {
        p.back.connection = connection;
        const auto generation = g_keys_gen.load(std::memory_order_relaxed);
        g_worker.Post(std::chrono::milliseconds(0),
                      [name, connection, generation, sender = p.sender, bell = p.back.bell] {
            u64 nonce{};
            if (RAND_bytes(reinterpret_cast<u8*>(&nonce), sizeof(nonce)) != 1 || !nonce)
                return;
            json request;
            ProbeTarget proof;
            {
                std::lock_guard guard(g.mutex);
                const auto peer = g.peers.find(name);
                if (generation != g_keys_gen.load(std::memory_order_relaxed) ||
                    peer == g.peers.end() || peer->second.sender != sender ||
                    peer->second.back.bell != bell || peer->second.back.connection != connection ||
                    peer->second.back.contacted || !ActiveSummon(peer->second, LeaseMs()))
                    return;
                // When our own router varies the UDP port, give the peer
                // fresh proof of our source before it answers the invitation.
                if (g.route.strict)
                    proof = PrepareProbe(peer->second);
                peer->second.back.challenge = nonce;
                peer->second.back.challenge_until = LeaseMs() + 10'000;
                request = {{"kind", "connect_back"}, {"name", g.name}, {"to", sender},
                           {"bell", bell}, {"nonce", nonce}};
            }
            proof.Send();
            Net::Trace::Note("requesting return path");
            COOP_NOTE(LOG_INFO, "asking {} to initiate the return path", name);
            Publish(std::move(request), false, generation, sender);
        });
    }
    // Only unanswered native activations reach here, at 500 ms intervals.
    if (attempt >= 10 && g.mapping_enabled && p.back.mapping == Probe::ReturnPath::Mapping::Idle &&
        (p.back.connection == connection || (!p.supports_back && !p.back.connection)))
        RequestMapping(p, now);
    return htons(p.route.Destination(now, p.pub_port, attempt));
}

bool TakeReturnPath(const std::string& name, u32 addr_nbo, u16 port_nbo, s32 connection, u64 nonce) {
    std::unique_lock lock(g.mutex, std::try_to_lock);
    if (!lock || !addr_nbo || !port_nbo) {
        if (!lock) {
            ++g.mutex.missed_return;
            Net::Trace::Note("return lock busy");
        }
        return false;
    }
    const auto it = g.peers.find(name);
    const auto now = LeaseMs();
    if (it == g.peers.end() || it->second.pub != Dotted(addr_nbo) ||
        !ActiveSummon(it->second, now) || !it->second.back.Take(connection, nonce, now)) {
        Net::Trace::Note("return proof rejected");
        return false;
    }
    Net::Trace::Note("return proof accepted");
    // The one-time challenge proves receipt of our encrypted invitation.
    // Learn only the port on the peer's existing IP, just like a signed probe.
    it->second.route.port = ntohs(port_nbo);
    it->second.route.expires_ms = now + 30'000;
    return true;
}

// Called with g_page_mutex held.
static std::string PageValueLocked(const std::string& key) {
    if (const auto it = g_page.find(key); it != g_page.end()) {
        return it->second;
    }
    const auto value = VR::Ini::ValueOf(IniText(), key);
    if (key == "friends_coop")
        return VR::Ini::FriendsCoopOn(value.value_or("1")) ? "1" : "0";
    return value.value_or("");
}

std::string PageValue(const std::string& key) {
    std::lock_guard lock(g_page_mutex);
    return PageValueLocked(key);
}

std::optional<std::string> SavedPassword() {
    std::lock_guard lock(g_page_mutex);
    if (PageValueLocked("friends_coop") == "0" || !Env("BBVR_FRIENDS_PASSWORD").empty())
        return std::nullopt;
    if (const auto it = g_page.find("friends_password"); it != g_page.end())
        return it->second;
    return VR::Ini::ValueOf(IniText(), "friends_password");
}

std::string ProfileNameBase() {
    std::lock_guard lock(g.mutex);
    return g.profile_name_base;
}

// Caller holds g.mutex. AwaitSeat reports RoomMissing for the retired
// ticket without disturbing a newer join or an established party.
static void CancelPendingJoin() {
    if (!g.pending_join)
        return;
    if (!g.Switching())
        LeaveNotice(g.pending_room, g.pending_join, 0, g.name, g.pending_route.value_or(g_keys_now));
    g.pending_join = g.pending_room = 0;
    g.pending_route.reset();
    g.seat_reply.reset();
    g.seat_owners.clear();
    g.seat_full = false;
}

// A canceled edit must never release its buffered bell or ticket into
// the still-active group.
static void CancelPasswordEdit(bool keep_search) {
    if (g.Switching()) {
        CancelPendingJoin();
        if (keep_search && g.my_claim.empty() && CanCarrySign()) {
            EndGuestWindow();
            g.my_bell.clear();
            g.sign_refresh.requested = false;
        } else {
            ForgetSign();
        }
    } else if (!keep_search && g.PausedSign()) {
        ForgetSign();
    }
    g.switching_to.clear();
    g.passwords.Submit({});
}

std::string SetPageValue(const std::string& key, const std::string& value) {
    std::lock_guard page_lock(g_page_mutex);
    g_page[key] = value;
    if (key == "friends_coop") {
        if (value == "0") {
            std::lock_guard lock(g.mutex);
            CancelPasswordEdit(false);
        }
        return Enabled() == (value == "1") ? std::string{}
                                           : std::string{"Co-op with friends changes at the next start."};
    }
    if (key != "friends_password") {
        return {};
    }
    if (PageValueLocked("friends_coop") == "0") {
        return "Password saved. Co-op with friends is off in settings.";
    }

    auto password = Normalized(value);
    std::unique_lock lock(g.mutex);
    if (!g.started) {
        return password.empty() ? std::string{} : std::string{"Co-op with friends uses it from the next start."};
    }
    if (password.empty()) {
        CancelPasswordEdit(true);
        return Enabled() ? "The current password stays active until you restart the game."
                         : std::string{};
    }
    // The worker takes the queued value before deriving its keys. A repeat
    // save during that interval must not retire a new join for the same group.
    const bool resume = g.PausedSign() && !g.pending_join && CanCarrySign();
    if (!resume && password == (g.Switching() ? g.switching_to : g.active_password))
        return {};

    WithdrawSign(g.PausedSign() ? resume : Enabled() || g.Switching());
    CancelPendingJoin();
    const char* notice = "Password changed. Ring your bell to find companions.";
    if (g.joined_room || (g.hosting && g.room.members_size() > 1)) {
        notice = "Password changed. Your current party remains connected.";
    } else if (!g.my_bell.empty() || g.hosting) {
        notice = "Password changed. Searching for new companions...";
    }
    if (password == g.active_password) {
        g.switching_to.clear();
        g.passwords.Submit({});
        RefreshDiscovery();
        return notice;
    }
    g.switching_to = password;
    const bool start_worker = g.passwords.Submit(std::move(password));
    lock.unlock();
    if (start_worker) {
        std::thread(RunPasswordEdits).detach();
    }
    return notice;
}

bool Enabled() {
    static const bool at_start = !Normalized(Setting("BBVR_FRIENDS_PASSWORD", "friends_password")).empty();
    return at_start || g_live_password.load(std::memory_order_acquire);
}

// Our local game service (the game's web addresses and its sign-in to 127.0.0.1): with a password,
// and without one while co-op with friends (the switch, on by default) and the community Chalice
// glyphs (on by default) are on, so a glyph's dungeon is found with no internet and no password
// (the user, 2026-12-14: "make chalice dungeons work offline as well", "Everyone"). Without a
// password nothing goes out: no relays, no address checks, no router mapping.
bool ServiceOn() {
    static const bool on =
        Enabled() || (VR::Ini::FriendsCoopOn(VR::Ini::ValueOf(IniText(), "friends_coop").value_or("1")) &&
                      CommunityGlyphsOn());
    return on;
}

void Start() {
    const bool discover = Enabled();
    {
        std::lock_guard lock(g.mutex);
        if (g.started || !ServiceOn()) {
            return;
        }
        g.started = true;
        if (discover) {
            std::lock_guard keys_lock(g_keys_mutex);
            g.active_password = Normalized(Setting("BBVR_FRIENDS_PASSWORD", "friends_password"));
            g_keys_now = DeriveKeys(g.active_password);
        }
        // (letters, digits, - and _ only, as the launcher's name box: it is the online ID)
        g.name.clear();
        for (const char c : Setting("BBVR_FRIENDS_NAME", "friends_name")) {
            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                c == '-' || c == '_') {
                g.name += c;
            }
        }
        g.name.resize(std::min<size_t>(g.name.size(), 16));
        const auto saved_base = VR::Ini::ValueOf(IniText(), "friends_profile_name");
        if (g.name.size() < 3 || !discover || saved_base == g.name) {
            // After sign-in the NP ID, account and game user must stay together.
            // A local-only sign-in cannot ask friends about a name collision.
            auto machine = Env("COMPUTERNAME");
            if (machine.empty()) {
                machine = Env("HOSTNAME");
            }
            const auto& profile = Common::FS::GetUserPath(Common::FS::PathType::UserDir);
            const auto seed = machine + "/" + Common::FS::PathToUTF8String(profile);
            if (g.name.size() < 3) {
                g.name = fmt::format("Hunter{:04}", Fnv64(seed) % 10000);
            }
            if (!discover || saved_base == g.name) {
                g.profile_name_base = g.name;
                g.name = ProfileOnlineName(g.name, Fnv64(seed + "/" + g.name));
            }
        }
        g.name_typed = g.name;
        g.start_tick_ms = LeaseMs();
        SetName(g.name);
        std::array<u8, 8> me{};
        RAND_bytes(me.data(), static_cast<int>(me.size()));
        g.me = Hex(me.data(), me.size());
        // Build an immutable list before any workers start. With no password the
        // relays stay dormant until the VR page supplies one.
        std::string list = Setting("BBVR_FRIENDS_RELAYS", "friends_relays");
        if (list == "-") {
            list.clear();
        } else if (list.empty()) {
            // (Not test.mosquitto.org any more: since 2026-12-10 it closes every connection
            // of ours a second after accepting it. It still works when a list names it.)
            list = "https://ntfy.sh,wss://broker.emqx.io:8084/mqtt";
        }
        for (size_t pos = 0; pos <= list.size();) {
            const size_t end = list.find(',', pos);
            std::string one = list.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
            while (!one.empty() && one.back() == '/') {
                one.pop_back();
            }
            if (!one.empty()) {
                auto r = std::make_unique<Relay>();
                r->url = one;
                r->mqtt = one.starts_with("ws://") || one.starts_with("wss://");
                g_relays.push_back(std::move(r));
            }
            if (end == std::string::npos) {
                break;
            }
            pos = end + 1;
        }
    }
    g_worker.thread = std::thread([] { g_worker.Run(); });
    g_worker.thread.detach();
    g_server.Get(".*", Serve);
    g_server.Post(".*", Serve);
    g_server.Put(".*", Serve);
    g_server.Delete(".*", Serve);
    const int port = g_server.bind_to_any_port("127.0.0.1");
    g.service_base = fmt::format("http://127.0.0.1:{}", port);
    std::thread([] { g_server.listen_after_bind(); }).detach();
    // The address check (up to 2 s), then the relays and the heartbeat, on their own thread: the
    // emulator's start no longer waits for them (2026-12-13, the user: "can we make it not block
    // the startup?"). The sign-in waits for the name anyway (OnlineName: 4 s after the start), by
    // which time the relays have been listening as long as before.
    std::thread([discover] {
        if (discover) {
            StartDiscovery();
        }
        // On unless friends_glyphs=0 (the user, 2026-12-14: "can we make that ON by default?").
        if (CommunityGlyphsOn()) {
            LoadCommunityGlyphs();
        }
    }).detach();
    if (discover) {
        COOP_NOTE(LOG_INFO,
                 "co-op with a password, no server: we are '{}' (game user {}), room {}..., {} "
                 "relay(s), our service at {}",
                 g.name, g.game_user, KeysNow().topic.substr(0, 6), g_relays.size(), g.service_base);
    } else {
        COOP_NOTE(LOG_INFO, "no co-op password: the local service alone (Chalice glyphs with no internet), at {}",
                  g.service_base);
    }
}

const std::string& OnlineName() {
    // Sign-in waits until 4 s after the start, so a friend already under our name is heard first
    // (Dispatch: the later one takes digits); then the name stays.
    for (;;) {
        {
            std::lock_guard lock(g.mutex);
            if (g.name_settled || LeaseMs() - g.start_tick_ms >= 4000) {
                g.name_settled = true;
                return g.name;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
}

u64 AccountId() {
    return g.account;
}

std::string ServiceBase() {
    return g.service_base;
}

std::string HostOverridesJson() {
    return fmt::format(R"({{"*": "{}"}})", g.service_base);
}

static void HandleRequest(const LoginPtr& login, ShadNet::CommandType cmd, u64 pkt_id,
                          const std::vector<u8>& payload) {
    using C = ShadNet::CommandType;
    using E = ShadNet::ErrorType;

    switch (cmd) {
    case C::ContextStart: {
        shadnet::ContextStartRequest req;
        if (Parse(payload, req)) {
            std::lock_guard lock(g.mutex);
            g.ctx_id = req.ctx_id();
        }
        Reply(login, cmd, pkt_id, E::NoError, {});
        return;
    }
    case C::ContextStop:
        Reply(login, cmd, pkt_id, E::NoError, {});
        return;
    case C::GetWorldInfoList: {
        shadnet::GetWorldInfoListReply rep;
        auto* w = rep.add_worlds();
        w->set_world_id(1);
        Reply(login, cmd, pkt_id, E::NoError, Blob(rep));
        return;
    }
    case C::CreateRoom: {
        shadnet::CreateRoomRequest req;
        if (!Parse(payload, req)) {
            Reply(login, cmd, pkt_id, E::Malformed, {});
            return;
        }
        u64 id = 0;
        RAND_bytes(reinterpret_cast<u8*>(&id), sizeof(id));
        id = (id & 0x00FFFFFFFFFFFFFFull) | 0x0100000000000000ull;
        shadnet::CreateJoinRoomResponse details;
        auto* rd = details.mutable_room_data();
        const u32 max = std::clamp<u32>(req.max_slots(), 2, 32);
        rd->set_public_slots(max);
        rd->set_open_public_slots(max - 1);
        rd->set_max_slot(max);
        rd->set_server_id(1);
        rd->set_world_id(req.world_id() ? req.world_id() : 1);
        rd->set_lobby_id(req.lobby_id());
        rd->set_room_id(id);
        rd->set_joined_slot_mask(1);
        rd->set_flags(req.flags());
        *rd->mutable_bin_attrs_internal() = req.internal_bin_attrs();
        *details.add_members() = Member(1, true, req.team_id(), req.member_bin_attrs());
        details.set_me_member_id(1);
        details.set_owner_member_id(1);
        shadnet::CreateRoomReply rep;
        rep.set_room_id(id);
        rep.set_server_id(1);
        rep.set_world_id(rd->world_id());
        rep.set_lobby_id(req.lobby_id());
        rep.set_member_id(1);
        rep.set_max_slots(max);
        rep.set_flags(req.flags());
        rep.set_cur_members(1);
        *rep.mutable_details() = details;
        {
            std::lock_guard lock(g.mutex);
            CloseHostedRoom();
            g.hosting = true;
            g.room = details;
            g.hosted_revision = 1;
            g.room_changed = true;
            // Before the reply: the game raises the owner's walls as soon as it hosts.
            VR::Coop::Walls::Publish(id, true);
        }
        COOP_NOTE(LOG_INFO, "our room {:#x} is open ({} slots)", id, max);
        Reply(login, cmd, pkt_id, E::NoError, Blob(rep));
        return;
    }
    case C::JoinRoom: {
        shadnet::JoinRoomRequest req;
        if (!Parse(payload, req)) {
            Reply(login, cmd, pkt_id, E::Malformed, {});
            return;
        }
        // (The host's room may reach us a moment after its summon, or a slow relay may lose it:
        // wait up to 16 s, resending the same admission ticket every 2 s.)
        u64 ticket;
        {
            std::lock_guard lock(g.mutex);
            if (g.pending_join || g.joined_room) {
                Reply(login, cmd, pkt_id, E::RoomAlreadyJoined, {});
                return;
            }
            ticket = ++g.next_join;
            g.pending_join = ticket;
            PrioritizeDiscovery();
            g.pending_room = req.room_id();
            g.pending_route.reset();
            if (const auto* route = RecoveryRoute(g.host_from))
                g.pending_route = *route;
            g.seat_full = false;
            g.seat_reply.reset();
        }
        auto j = Here();
        j["kind"] = "join_request";
        if (VR::Coop::Walls::installed.load())
            j["walls_v1"] = true;
        j["room"] = req.room_id();
        j["ticket"] = ticket;
        const auto member = Member(0, false, req.team_id(), req.member_bin_attrs()).SerializeAsString();
        j["member"] = ToB64(reinterpret_cast<const u8*>(member.data()), member.size());
        AwaitSeat(login, pkt_id, req.room_id(), ticket, j, 64);
        return;
    }
    case C::LeaveRoom: {
        shadnet::LeaveRoomRequest req;
        Parse(payload, req);
        shadnet::LeaveRoomReply rep;
        rep.set_room_id(req.room_id());
        {
            std::lock_guard lock(g.mutex);
            if (g.hosting && g.room.room_data().room_id() == req.room_id()) {
                CloseHostedRoom();
            } else if (g.pending_join && g.pending_room == req.room_id()) {
                CancelPendingJoin();
            } else if (g.joined_room && g.joined_room == req.room_id()) {
                LeaveGuestRoom();
            }
        }
        Reply(login, cmd, pkt_id, E::NoError, Blob(rep));
        return;
    }
    case C::RequestSignalingInfos: {
        shadnet::RequestSignalingInfosRequest req;
        Parse(payload, req);
        shadnet::RequestSignalingInfosReply rep;
        bool found = false;
        {
            std::lock_guard lock(g.mutex);
            const auto* peer = FindPeer(req.target_npid());
            if (const auto member = GuestFallback(req.target_npid(), peer)) {
                rep.set_target_ip(member->selected.address);
                rep.set_target_port(member->selected.port);
                found = true;
            } else if (peer) {
                const auto [a, port] = Reach(*peer);
                rep.set_target_ip(a);
                rep.set_target_port(port);
                found = true;
            }
            if (found)
                rep.set_target_npid(req.target_npid());
        }
        if (!found) {
            COOP_NOTE(LOG_WARNING, "no address for '{}' yet", req.target_npid());
        }
        Reply(login, cmd, pkt_id, found ? E::NoError : E::NotFound, found ? Blob(rep) : std::vector<u8>{},
              std::chrono::milliseconds(5));
        return;
    }
    case C::GetRoomMemberDataExternalList: {
        shadnet::GetRoomMemberDataExternalListRequest req;
        Parse(payload, req);
        shadnet::GetRoomMemberDataExternalListReply rep;
        std::lock_guard lock(g.mutex);
        const shadnet::CreateJoinRoomResponse* d = nullptr;
        if (g.hosting && g.room.room_data().room_id() == req.room_id()) {
            d = &g.room;
        } else if (const auto it = g.rooms.find(req.room_id()); it != g.rooms.end()) {
            d = &it->second.details;
        }
        if (d != nullptr) {
            for (const auto& m : d->members()) {
                auto* x = rep.add_members();
                x->set_npid(m.npid());
                x->set_member_id(m.member_id());
                x->set_account_id(m.account_id());
                x->set_platform(m.platform());
                x->set_join_date(m.join_date());
                x->set_role(m.member_id() == d->owner_member_id() ? NpMatching2::ORBIS_NP_MATCHING2_ROLE_OWNER
                                                                  : NpMatching2::ORBIS_NP_MATCHING2_ROLE_MEMBER);
            }
        }
        Reply(login, cmd, pkt_id, E::NoError, Blob(rep));
        return;
    }
    case C::SetRoomDataInternal:
    case C::SetRoomDataExternal:
    case C::KickoutRoomMember: {
        shadnet::LeaveRoomReply rep; // (all three replies are { uint64 room_id = 1; })
        shadnet::SetRoomDataInternalRequest any;
        Parse(payload, any);
        rep.set_room_id(any.room_id());
        Reply(login, cmd, pkt_id, E::NoError, Blob(rep));
        return;
    }
    case C::SetUserInfo:
        Reply(login, cmd, pkt_id, E::NoError, Blob(shadnet::SetUserInfoReply{}));
        return;
    case C::GetUserInfoList:
        Reply(login, cmd, pkt_id, E::NoError, Blob(shadnet::GetUserInfoListReply{}));
        return;
    case C::GetRoomDataExternalList:
        Reply(login, cmd, pkt_id, E::NoError, Blob(shadnet::GetRoomDataExternalListReply{}));
        return;
    case C::SearchRoom:
        Reply(login, cmd, pkt_id, E::NoError, Blob(shadnet::SearchRoomReply{}));
        return;
    default:
        LOG_INFO(Lib_NpMatching2, "friends: request {} not served here", static_cast<u16>(cmd));
        Reply(login, cmd, pkt_id, E::Unsupported, {});
        return;
    }
}

// Matching2 already validated the room and peer before reporting direct contact.
void NoteDirectMember(u64 room, u32 member, u64 joined_at, u32 addr_nbo, u16 port_nbo) {
    std::lock_guard lock(g.mutex);
    if (room && room == g.joined_room) {
        if (member == 1) {
            g.joined_seen_ms = LeaseMs();
        } else if (member >= 2 && member < g.joined_members.size() && member != g.joined_member &&
                   joined_at && g.joined_members[member].joined_at == joined_at) {
            auto& seat = g.joined_members[member];
            if (seat.confirmed_addr_nbo != addr_nbo || seat.confirmed_port_nbo != port_nbo) {
                seat.confirmed_addr_nbo = addr_nbo;
                seat.confirmed_port_nbo = port_nbo;
                seat.verified_lan_nbo = 0;
                seat.verified_lan_port_nbo = 0;
                seat.replacement_port_nbo = 0;
            }
        }
    } else if (g.hosting && room == g.room.room_data().room_id() && member >= 2) {
        for (auto& [sender, seat] : g.seats) {
            if (seat.id == member) {
                seat.seen_ms = LeaseMs();
                break;
            }
        }
    }
}

u32 GuestRouteRevision() {
    return guest_route_revision.load(std::memory_order_relaxed);
}

// Caller holds g.mutex. The host, another login and a replacement occupant
// of the same slot cannot contribute proofs to this guest.
static GuestMembership* CurrentGuest(u64 room, u32 member, u64 joined_at) {
    if (!room || room != g.joined_room || member < 2 || member >= g.joined_members.size() ||
        member == g.joined_member || !joined_at)
        return nullptr;
    auto& seat = g.joined_members[member];
    return seat.joined_at == joined_at ? &seat : nullptr;
}

GuestCandidate AlternateGuestRoute(u64 room, u32 member, u64 joined_at, bool prefer_lan) {
    std::lock_guard lock(g.mutex);
    const auto* seat = CurrentGuest(room, member, joined_at);
    if (!seat)
        return {};
    const auto guest = JoinedEndpoint(seat->name);
    if (!guest || !guest->confirmed)
        return {};
    // Don't let an unrelated port change hide the other guest's LAN choice.
    const auto* lan = guest->SharedLan();
    const bool check_lan = lan && !guest->verified_lan && guest->selected.address == g.route.pub;
    if ((!prefer_lan || !check_lan) && guest->HasReplacement() && !guest->VerifiedReplacement())
        return {seat->confirmed_addr_nbo, htons(guest->advertised_port)};
    in_addr addr{};
    if (check_lan && inet_pton(AF_INET, lan->address.c_str(), &addr) == 1)
        return {addr.s_addr, htons(static_cast<u16>(lan->port))};
    return {};
}

void NoteAlternateGuest(u64 room, u32 member, u64 joined_at, u32 addr_nbo, u16 port_nbo) {
    std::lock_guard lock(g.mutex);
    auto* seat = CurrentGuest(room, member, joined_at);
    if (!seat)
        return;
    const auto guest = JoinedEndpoint(seat->name);
    if (!guest || !guest->confirmed)
        return;
    if (guest->HasReplacement() && addr_nbo == seat->confirmed_addr_nbo &&
        port_nbo == htons(guest->advertised_port)) {
        seat->replacement_port_nbo = port_nbo;
    } else if (guest->selected.address == g.route.pub && guest->other &&
               guest->other->Matches(Dotted(addr_nbo), port_nbo)) {
        seat->verified_lan_nbo = addr_nbo;
        seat->verified_lan_port_nbo = port_nbo;
    }
}

void SendSeamlessNote(const std::string& event, s64 value) {
    if (!Enabled()) {
        return;
    }
    std::string name;
    u64 left_ticket = 0;
    std::vector<Keys> routes;
    {
        std::lock_guard lock(g.mutex);
        name = g.name;
        const auto room = static_cast<u64>(value);
        if (event == "drop" && !g.joined_room && room && room == g.last_joined_room)
            left_ticket = g.last_joined_ticket;
        if (event == "drop" && !g.recovery.empty() && g.recovery.begin()->second.room == room &&
            !(g.hosting && g.room.room_data().room_id() == room)) {
            // Native teardown already emptied the roster. Send only to the
            // lost party's groups, never to an unrelated new password.
            const auto now = LeaseMs();
            for (const auto& [_, peer] : g.recovery) {
                if (peer.listen && now < peer.until &&
                    std::none_of(routes.begin(), routes.end(), [&](const auto& k) { return k.topic == peer.keys.topic; }))
                    routes.push_back(peer.keys);
            }
            if (g.party.room == room && std::any_of(g.party.recent.begin(), g.party.recent.end(),
                    [](const auto& guest) { return !g.recovery.contains(guest.first); }))
                routes.push_back(g_keys_now); // a guest joined on the current password
        } else {
            routes = HostRoutes();
            if (g.guest_route)
                routes.push_back(*g.guest_route);
            else if (routes.empty() || g.room.members_size() > static_cast<int>(g.host_routes.size()) + 1)
                routes.push_back(g_keys_now);
        }
    }
    // Three copies a second apart under one trip number (a relay may drop one; the receiver keeps
    // one, and a second trip to the same lamp soon after is a note of its own).
    static std::atomic<u64> trips{0};
    const u64 trip = (static_cast<u64>(UnixMs()) << 8) + (trips.fetch_add(1) & 0xFF);
    for (int i = 0; i < 3; ++i) {
        g_worker.Post(std::chrono::milliseconds(1000 * i), [event, value, name, trip, routes, left_ticket] {
            json msg{{"kind", "seamless"}, {"name", name}, {"event", event}, {"value", value},
                     {"trip", trip}};
            if (left_ticket)
                msg["left_ticket"] = left_ticket;
            PublishParty(std::move(msg), routes);
        });
    }
    LOG_INFO(Lib_NpMatching2, "friends: a seamless note to the friends: {} {}", event, value);
}

u32 LogoutCount() {
    return g_logout_count.load(std::memory_order_relaxed);
}

void ForgetRejoinParty() {
    SetSeamlessRejoin(false);
    std::lock_guard lock(g.mutex);
    g.party = {};
    ClearRecovery();
    // These fields also identify the host for live room updates. If a new session has
    // already joined, keep its transport and discard only remembered recovery state.
    if (!g.joined_room) {
        g.last_joined_room = g.last_joined_ticket = 0;
        g.host_from.clear();
        g.host_name.clear();
    }
    std::lock_guard notes_lock(g_notes_mutex);
    g_notes.clear();
    g_notes_seen.clear();
}

void SetSeamlessRejoin(bool on, bool same_area, u64 origin) {
    // Single writer (game thread). Publish policy changes together under the sign-search lock.
    static bool ringing = false, dungeon = false;
    static u64 last_origin = 0;
    if (on == ringing && (!on || (same_area == dungeon && origin == last_origin))) {
        if (on) {
            g_rejoin_any_until.store(UnixMs() + 3'000, std::memory_order_relaxed);
        }
        return;
    }
    ringing = on;
    dungeon = same_area;
    last_origin = origin;
    {
        std::lock_guard lock(g.mutex);
        g_rejoin_origin = on ? origin : 0;
        g_rejoin_same_area = same_area;
        g_rejoin_any_until.store(on ? UnixMs() + 3'000 : 0, std::memory_order_relaxed);
    }
    LOG_INFO(Lib_NpMatching2, "friends: seamless rejoin {}",
                 !on         ? "over: signs match by area again"
                 : same_area ? "on, in a Chalice Dungeon: our partner's sign, in the same dungeon"
                             : "on: our partner's sign from any area");
}

int DisconnectPartySize(u64 room, bool host) {
    std::lock_guard lock(g.mutex);
    if (!room || !g.login) {
        return 0;
    }
    if (!host) {
        return room == g.last_joined_room && !g.host_from.empty() ? 2 : 0;
    }
    if (g.hosting && !g.room_guests.empty()) {
        if (room != g.room.room_data().room_id()) {
            return 0; // A newer occupied room owns our matchmaking now.
        }
        g.party.Remember(room, g.room_guests, UnixMs());
        ListenForReturningGuests(room);
    }
    return g.party.Prepare(room);
}

RejoinPresence DisconnectPresence(u64 origin, const RejoinLinks& links, s64 retained_since) {
    std::lock_guard lock(g.mutex);
    const auto& expected = g.party.lost_guests;
    if (!origin || origin != g.party.lost_room || !g.hosting || !links.room ||
        (links.room == origin && !retained_since) ||
        links.room != g.room.room_data().room_id() || expected.empty() || expected.size() > 32) {
        return {};
    }
    RejoinPresence result{0, true};
    u32 bit = 1;
    for (const auto& name : expected) {
        s64 seen = 0;
        for (const auto& member : g.room.members()) {
            const u32 id = member.member_id();
            if (member.npid() != name || id < 2 || id > links.seen.size()) {
                continue;
            }
            seen = links.seen[id - 1];
            if (seen > 0 && seen >= g.admission_ns[id - 1]) {
                result.live |= bit;
            }
            break;
        }
        // A hello from just before the last guest arrived cannot complete the reunion.
        result.complete &= seen > 0 && seen >= g.last_admission_ns && seen >= retained_since;
        bit <<= 1;
    }
    return result;
}

bool TakeSeamlessNote(std::string& event, s64& value) {
    std::lock_guard lock(g_notes_mutex);
    if (g_notes.empty()) {
        return false;
    }
    std::tie(event, value) = g_notes.front();
    g_notes.pop_front();
    return true;
}

// Under g.mutex, only on the gateway thread. Don't renew for idle sign-in,
// unsuccessful summons or a different member of a three-player room.
static bool MappingNeeded(bool renewal) {
    using Mapping = Probe::ReturnPath::Mapping;
    const auto now = LeaseMs();
    for (const auto& [_, p] : g.peers) {
        if (!renewal) {
            if (p.back.mapping == Mapping::Pending && ActiveSummon(p, now, false))
                return true;
        } else if (p.back.mapping == Mapping::Linked) {
            if (p.back.sign_key.empty()) {
                if (g.joined_room && g.host_from == p.sender)
                    return true;
            } else if (const auto seat = g.seats.find(p.sender);
                       g.hosting && seat != g.seats.end() && seat->second.id) {
                return true;
            }
        }
    }
    return false;
}

static void FinishMappingRequests() {
    for (auto& [_, p] : g.peers) {
        if (p.back.mapping == Probe::ReturnPath::Mapping::Pending)
            p.back.mapping = Probe::ReturnPath::Mapping::Tried;
    }
}

// Called after successful local sign-in and after the UPnP singleton was started.
// Never put gateway I/O on the game, relay, heartbeat or socket receive threads.
// Stop renewing on logout. Short leases expire even on a crash, without a
// wildcard delete that could remove another process's replacement mapping.
void StartRouterMapping() {
    {
        std::lock_guard lock(g.mutex);
        g.router_ready = true;
        if (!Enabled())
            return; // first live password resumes here after installing its keys
    }
    // (On unless friends_port_mapping=0: the user, 2026-12-14, "On by default".)
    if (Setting("BBVR_FRIENDS_PORT_MAPPING", "friends_port_mapping") == "0" ||
        Net::P2PIsLoopbackOnly()) {
        return;
    }
    static std::jthread mapping([](std::stop_token stop) {
        auto& router = Net::UPnPClient::Instance();
        Net::Router::Request request{};
        if (RAND_bytes(request.nonce.data(), static_cast<int>(request.nonce.size())) != 1)
            return;
        const auto owner = "BBVR-" + Hex(request.nonce.data(), 8);
        {
            std::lock_guard lock(g.mutex);
            g.mapping_enabled = true;
        }
        router.WaitReady(5000);
        std::unique_lock lock(g.mutex);
        auto protocol = Net::Router::Protocol::Upnp;
        s64 renew_at = 0;
        bool retried = false;
        while (!stop.stop_requested()) {
            const auto now = LeaseMs();
            const bool renewal = g.mapped_until > now;
            if (!renewal) {
                if (g.mapped_until) {
                    for (auto& [_, p] : g.peers) {
                        if (p.back.mapping == Probe::ReturnPath::Mapping::Linked)
                            p.back.mapping = Probe::ReturnPath::Mapping::Tried;
                    }
                    g.mapped_until = 0;
                    g.announce = true; // switch back to the STUN port
                }
                // A late response or a denied request cannot re-arm this bell.
                retried = false;
                protocol = Net::Router::Protocol::Upnp;
                // Leave the bell pending while discovery is incomplete. On
                // wake, recheck that the same summon still needs a mapping.
                const auto ready = [] {
                    return g.login && g.route.HasMappingEndpoints() && MappingNeeded(false);
                };
                if (!ready()) {
                    g.mapping_changed.wait(lock, stop, ready);
                    continue;
                }
            } else if (now < renew_at || !MappingNeeded(true)) {
                // Keep a confirmed port usable until it expires. Only renew
                // for a peer that actually answered and is still in the room.
                const auto expiry = g.mapped_until;
                const auto wake = now < renew_at ? renew_at : expiry;
                g.mapping_changed.wait_for(lock, stop, std::chrono::milliseconds(wake - now), [&] {
                    return g.mapped_until != expiry ||
                           (LeaseMs() >= renew_at && MappingNeeded(true));
                });
                continue;
            }
            const auto session = g.login;
            const auto generation = g_keys_gen.load(std::memory_order_relaxed);
            const auto lan = g.route.lan;
            const auto pub = g.route.pub;
            request.port = g.route.lan_port;
            request.stun_addr = g.route.stun_addr;
            const u16 previous = renewal ? g.mapped_port : 0;
            if (inet_pton(AF_INET, lan.c_str(), request.lan.data()) != 1 ||
                inet_pton(AF_INET, pub.c_str(), request.pub.data()) != 1 ||
                !Net::Router::Private(request.lan) || !Net::Router::PublicCandidate(request.pub) ||
                request.port < 1024) {
                COOP_NOTE(LOG_INFO, "router mapping skipped for this network, using direct probes");
                FinishMappingRequests();
                g.mapped_until = 0;
                continue;
            }
            const auto start = LeaseMs();
            lock.unlock();
            const auto lease = router.MapGamePort(request, owner, protocol, previous);
            lock.lock();
            if (stop.stop_requested())
                break;
            if (g.login != session || generation != g_keys_gen.load(std::memory_order_relaxed) ||
                lan != g.route.lan || pub != g.route.pub || request.port != g.route.lan_port ||
                !MappingNeeded(renewal)) {
                // The router may already have acted. Never publish or renew
                // that result after cancellation, rekey or a late direct reply.
                continue;
            }
            if (lease.RetryRenewal(retried, LeaseMs(), g.mapped_until)) {
                retried = true;
                renew_at = LeaseMs() + 2000;
                continue;
            }
            retried = false;
            FinishMappingRequests();
            const auto expires = start + static_cast<s64>(lease.seconds) * 1000;
            if (!lease || expires <= LeaseMs() + 5000) {
                COOP_NOTE(LOG_INFO, "temporary UDP mapping {} failed ({}: {}, result {}, {} ms)",
                          renewal ? "renewal" : "request",
                          protocol == Net::Router::Protocol::Upnp ? "UPnP" :
                          protocol == Net::Router::Protocol::NatPmp ? "NAT-PMP" : "PCP",
                          lease.Problem(), lease.result, LeaseMs() - start);
                renew_at = g.mapped_until; // no repeat after refusal
                continue;
            }
            if (previous != lease.port) {
                COOP_NOTE(LOG_INFO, "{} confirmed UDP port {} for {} seconds",
                          protocol == Net::Router::Protocol::Upnp ? "UPnP" :
                          protocol == Net::Router::Protocol::NatPmp ? "NAT-PMP" : "PCP",
                          lease.port, lease.seconds);
                g.announce = true;
            }
            g.mapped_port = lease.port;
            g.mapped_until = expires;
            const auto confirmed = LeaseMs();
            renew_at = confirmed + (expires - confirmed) / 2;
        }
    });
}

void SignIn(const std::shared_ptr<ShadNet::ShadNetClient>& client) {
    auto login = std::make_shared<Login>(client);
    {
        std::lock_guard lock(g.mutex);
        if (g.login) {
#ifdef BBVR_UDP_RELAY
            Net::UdpRelay::game_routes.Invalidate();
#endif
            for (auto& [_, peer] : g.peers) {
                FinishSummon(peer, "new login");
                peer.back = {};
                peer.direct = {};
            }
            g.mapped_until = 0;
        }
        g.login = login;
        g.mapping_changed.notify_all();
    }
    client->StartLocal(OnlineName(), AccountId(),
        [login](auto&, auto cmd, u64 id, const std::vector<u8>& payload) {
            PostForLogin(login, std::chrono::milliseconds(0), [login, cmd, id, payload](auto&) {
                HandleRequest(login, cmd, id, payload);
            });
        });
}

void SignOut(const std::shared_ptr<ShadNet::ShadNetClient>& client) {
    LoginPtr login;
    {
        std::lock_guard lock(g.mutex);
        login = g.login;
    }
    if (!login || login->client.lock() != client) {
        return;
    }
    std::lock_guard dispatch(login->dispatch);
    login->active = false;
    std::unique_lock lock(g.mutex);
    if (g.login != login) {
        return;
    }
    CancelPendingJoin();
    LeaveGuestRoom();
    WithdrawSign();
    g.login.reset();
#ifdef BBVR_UDP_RELAY
    Net::UdpRelay::game_routes.Invalidate();
#endif
    for (auto& [_, peer] : g.peers) {
        FinishSummon(peer, "sign out");
        peer.back = {};
        peer.direct = {};
    }
    g.mapped_until = 0;
    g.mapping_changed.notify_all();
    g_rejoin_any_until.store(0, std::memory_order_relaxed);
    {
        std::lock_guard notes_lock(g_notes_mutex);
        g_notes.clear();
        g_notes_seen.clear();
    }
    g_logout_count.fetch_add(1, std::memory_order_relaxed);
    g.ctx_id = 0;
    CloseHostedRoom();
    g.joined_host.clear();
    g.host_from.clear();
    g.host_name.clear();
    g.party = {};
    ClearRecovery();
    g.last_joined_room = g.last_joined_ticket = 0;
    g.signs.clear();
    g.rooms.clear();
    g.announce = true;
}

} // namespace Libraries::Np::Friends
