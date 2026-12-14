// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later

#include "core/libraries/np/friends/friends_coop.h"
#include "core/libraries/np/friends/community_glyphs.h"
#include "core/libraries/np/friends/rejoin_party.h"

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
#include <vector>

#include <httplib.h>
#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>

#include "common/logging/log.h"
#include "common/path_util.h"
#include "common/render_diagnostic.h"
#include "common/singleton.h"
#include "core/libraries/network/net_util.h"
#include "core/libraries/network/sockets.h"
#include "core/libraries/np/np_types2.h"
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
struct Peer {
    u64 account{};
    std::string pub;  // its internet address (STUN), dotted; empty: not known
    u16 pub_port{};   // ... and port there (host order)
    std::string lan;  // its home network address
    u16 lan_port{};
    bool strict{};    // its router gave two STUN servers two ports: direct connections may fail
    s64 seen_ms{};
};
constexpr s64 SignRefreshMs = 30'000;
constexpr s64 SignLifetimeMs = 3 * SignRefreshMs;
constexpr s64 ClaimRetryMs = 45'000; // Allow for discovery and the 16 s seat request.

struct Sign {
    std::string raw; // the game's create body
    json obj;
    std::string from;
    s64 seen_ms{};
    std::string bell;
    bool claimed{};
    std::string name;
};
struct RemoteRoom {
    std::string owner;
    shadnet::CreateJoinRoomResponse details; // as its owner has it
    s64 seen_ms{};
    u64 revision{};
    std::string sender;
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

struct GuestMembership {
    std::string name;
    u64 joined_at{};
};

struct State {
    LoginPtr login;
    std::map<std::string, Seat> seats; // host-owned, keyed by the guest process ID
    u64 next_join{}, pending_join{}, pending_room{}, joined_ticket{};
    std::optional<shadnet::CreateJoinRoomResponse> seat_reply;
    bool seat_full{};
    u64 hosted_revision{}, seat_revision{}, joined_revision{};
    bool joined_delivered{};
    std::array<GuestMembership, 33> joined_members; // indexed by the game's member ID
    std::mutex mutex;
    bool started{false};
    std::string name;
    std::string name_typed;      // as the player chose it (a clash with a friend's adds digits)
    s64 start_ms{};              // this run's start: a friend who started earlier keeps a shared name
    bool name_settled{false};    // signed in under `name`: it no longer changes
    bool clash_logged{false};
    u64 account{};
    u32 game_user{};             // the game's own UserId (its login)
    std::string session;         // the game's own SessionId
    u32 next_chara{};
    std::string me;              // this run's sender id
    u64 seq{};
    std::string service_base;
    // Where we are: the home network address and the game's port; the internet address and port
    // two STUN servers see (empty until they answer).
    std::string lan;
    u16 lan_port{};
    std::string pub;
    u16 pub_port{};
    bool strict{};
    bool announce{false};       // a newcomer: say who we are soon
    bool room_changed{false};
    s64 sign_sent_ms{};
    // Learned from the relays.
    std::map<std::string, Peer> peers;              // by online name
    std::map<std::string, Sign> signs;              // by SessionId:UserId
    std::map<std::pair<u64, std::string>, s64> closed_rooms; // rejects reordered room and seat adverts
    std::map<u64, RemoteRoom> rooms;                // by room id
    std::string my_bell, my_claim;
    s64 claim_retry_ms{}; // Steady deadline, armed on first delivery to the game.
    u64 next_bell{};
    std::map<std::string, std::pair<u64, s64>> last_sign; // relay order per sender, including removal
    std::set<std::pair<std::string, u64>> seen;     // (sender, seq) already taken
    // Ours.
    std::string my_sign_key;                        // advertising (guest)
    std::string host_from;                          // the host whose summon we took last (guest)
    std::string host_name;                          // his name: the same host after a restart (a new run
                                                    // has a new `from`)
    HostParty party;
    HostParty::Guests room_guests;
    s64 last_admission_ns{};
    std::array<s64, 32> admission_ns{}; // indexed by current member ID minus one
    u64 last_joined_room{}; // confirmed guest membership, retained through teardown
    std::string seat_from; // sender of the pending ticket's accepted reply
    u32 ctx_id{};
    bool hosting{false};
    shadnet::CreateJoinRoomResponse room;           // the room we own
    u64 joined_room{};                              // the room we joined as a guest
    std::string joined_host, pending_host;
    s64 joined_seen_ms{};
    u32 joined_member{};
};
State g;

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
//  - MQTT over a secure WebSocket (wss://broker.emqx.io:8084/mqtt, wss://test.mosquitto.org:8081/
//    mqtt): one connection, the topic bbvr/<room>, QoS 0.
void Dispatch(const json& m, u32 generation);

bool Deliver(std::string_view sealed) {
    std::string plain;
    u32 generation;
    if (!Open(KeysNow(&generation), sealed, plain)) {
        return false; // (not ours, or tampered with)
    }
    const json m = json::parse(plain, nullptr, false);
    if (m.is_object()) {
        // (A field of the wrong type, from a friend's other build or a bad message, makes
        // json::value() throw; on a relay thread that would end the game.)
        try {
            Dispatch(m, generation);
        } catch (const json::exception& e) {
            LOG_WARNING(Lib_NpMatching2, "friends: a message we could not read was dropped ({})", e.what());
        }
    }
    return true;
}

struct Relay {
    std::string url;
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
    std::condition_variable outbound_cv;
    struct Message { std::string topic, text; };
    std::deque<Message> outbound;
    // ntfy: the open stream (with `mutex`), stopped when the room changes (Rekey).
    httplib::Client* stream{nullptr};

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
std::string MqttTopic() {
    return "bbvr/" + KeysNow().topic;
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
            std::string sub;
            sub += '\x00', sub += '\x01'; // packet id 1
            PutString(sub, MqttTopic());
            sub += '\x00'; // QoS 0
            const std::string c = MqttPacket(0x10, connect), s = MqttPacket(0x82, sub);
            if (ws->send(c.data(), c.size()) && ws->send(s.data(), s.size())) {
                r->ws = ws;
                subscription.unlock();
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
                                Deliver(std::string_view(body).substr(2 + tlen));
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

void NtfyRun(Relay* r) {
    const auto [base, prefix] = SplitBase(r->url);
    std::string since = std::to_string(UnixMs() / 1000 - 45); // (with a friend's last 30 s "here")
    int backoff = 5;
    for (;;) {
        httplib::Client cli(base);
        cli.set_connection_timeout(8);
        cli.set_read_timeout(120); // (ntfy sends a keepalive event every 45 s)
        std::string partial;
        bool opened = false; // (coop.txt: the stream answered)
        const auto t0 = Clock::now();
        // A new room (Rekey) ends this stream; the next one asks for the new room at once.
        const u32 gen = g_keys_gen.load();
        {
            std::lock_guard lock(r->mutex);
            r->stream = &cli;
        }
        const auto res = cli.Get(prefix + "/" + KeysNow().topic + "/json?since=" + since,
                                 [&](const char* data, size_t len) {
                                     if (g_keys_gen.load() != gen) {
                                         return false;
                                     }
                                     if (!opened) {
                                         opened = true;
                                         COOP_NOTE(LOG_INFO, "relay {} connected (ntfy)", HostOf(r->url));
                                     }
                                     partial.append(data, len);
                                     size_t nl;
                                     while ((nl = partial.find('\n')) != std::string::npos) {
                                         const json ev = json::parse(partial.substr(0, nl), nullptr, false);
                                         partial.erase(0, nl + 1);
                                         if (ev.is_object() && ev.value("event", "") == "message") {
                                             since = ev.value("id", since);
                                             Deliver(ev.value("message", ""));
                                         }
                                     }
                                     return true;
                                 });
        {
            std::lock_guard lock(r->mutex);
            r->stream = nullptr;
        }
        if (g_keys_gen.load() != gen) {
            since = std::to_string(UnixMs() / 1000 - 45);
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
        {
            std::unique_lock lock(r->mutex);
            r->outbound_cv.wait(lock, [&] { return !r->outbound.empty(); });
            m = std::move(r->outbound.front());
            r->outbound.pop_front();
        }
        if (m.topic != KeysNow().topic) {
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
            const auto res = cli.Post(prefix + "/" + m.topic, m.text, "text/plain");
            if (!res || res->status / 100 != 2) {
                COOP_NOTE(LOG_WARNING, "relay {} refused a message ({})", HostOf(r->url),
                            res ? std::to_string(res->status) : httplib::to_string(res.error()));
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

void Publish(json msg, bool mqtt_only = false) {
    if (TestCut()) {
        return;
    }
    const Keys keys = KeysNow();
    {
        std::lock_guard lock(g.mutex);
        msg["v"] = 1;
        msg["from"] = g.me;
        msg["seq"] = ++g.seq;
        msg["t"] = UnixMs();
    }
    const auto text = Seal(keys, msg.dump());
    if (text.empty()) {
        return;
    }
    if (Net::PacketLogOn()) {
        Net::PacketLogLine(mqtt_only ? "RELAY OUT (mqtt only)" : "RELAY OUT", msg.dump());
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
            r->outbound.push_back({keys.topic, text});
        }
        r->outbound_cv.notify_one();
    }
}

// A new password while the game runs (the in-game VR page): the new room's key (on a thread of its
// own: the key takes a moment to make), the relays moved to the new room, and what was heard in
// the old one forgotten. We then say who we are there (and our room or sign) as a newcomer would.
// The game's own connections (a friend already in our world) are not touched.
void ApplyRoomKeys(const Keys& k) {
    std::string old_topic;
    {
        std::lock_guard lock(g.mutex);
        {
            std::lock_guard keys_lock(g_keys_mutex);
            old_topic = g_keys_now.topic;
            if (k.topic == old_topic) {
                return;
            }
            g_keys_now = k;
            g_keys_gen.fetch_add(1, std::memory_order_relaxed);
        }
        g.peers.clear();
        g.signs.clear();
        g.rooms.clear();
        g.closed_rooms.clear();
        g.last_sign.clear();
        g.my_claim.clear();
        g.my_bell.clear();
        g.announce = true;
        g.room_changed = true;
        g.sign_sent_ms = 0;
    }
    for (auto& rp : g_relays) {
        Relay* r = rp.get();
        if (r->mqtt) {
            // The new room's subscription on the open connection, the old one's dropped.
            std::lock_guard subscription(r->subscription_mutex);
            if (auto ws = r->ws.load()) {
                std::string sub;
                sub += '\x00', sub += '\x02'; // packet id 2
                PutString(sub, "bbvr/" + k.topic);
                sub += '\x00'; // QoS 0
                std::string unsub;
                unsub += '\x00', unsub += '\x03'; // packet id 3
                PutString(unsub, "bbvr/" + old_topic);
                const std::string a = MqttPacket(0x82, sub), b = MqttPacket(0xA2, unsub);
                ws->send(a.data(), a.size());
                ws->send(b.data(), b.size());
            }
        } else {
            std::lock_guard lock(r->mutex);
            if (r->stream != nullptr) {
                r->stream->stop();
            }
        }
    }
    LOG_INFO(Lib_NpMatching2, "friends: a new password from the VR page: room {}...",
             k.topic.substr(0, 10));
}

// Only one worker can change subscriptions. Rapid edits replace the pending value without
// making the game thread wait for key derivation, a relay write, or the previous edit.
void Rekey(const std::string& typed) {
    static std::mutex mutex;
    static std::string pending;
    static bool running = false;
    std::lock_guard lock(mutex);
    pending = typed;
    if (running) {
        return;
    }
    std::thread([] {
        std::unique_lock next(mutex);
        while (!pending.empty()) {
            std::string password;
            password.swap(pending);
            next.unlock();
            auto keys = DeriveKeys(password);
            next.lock();
            if (pending.empty()) {
                next.unlock();
                ApplyRoomKeys(keys);
                next.lock();
            }
        }
        running = false;
    }).detach();
    running = true;
}

// ---- where we can be reached (STUN, RFC 5389) ----------------------------------------------------
struct StunAsk {
    std::array<u8, 12> txn{};
    std::string server;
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

void OnStun(u32, u16, const u8* d, size_t n) {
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
                a.mapped = fmt::format("{}.{}.{}.{}", ip >> 24, (ip >> 16) & 255, (ip >> 8) & 255, ip & 255);
                a.mapped_port = port;
                a.done = true;
                if (type == 0x0020) {
                    break; // (the XOR form wins)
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
std::string LanAddress() {
    const auto s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_port = htons(53);
    to.sin_addr.s_addr = htonl(0x08080808);
    std::string out = "127.0.0.1";
    if (::connect(s, reinterpret_cast<sockaddr*>(&to), sizeof(to)) == 0) {
        sockaddr_in me{};
        socklen_t len = sizeof(me);
        if (::getsockname(s, reinterpret_cast<sockaddr*>(&me), &len) == 0 && me.sin_addr.s_addr != 0) {
            out = Dotted(me.sin_addr.s_addr);
        }
    }
    CloseUdp(s);
    return out;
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
void AskStun() {
    const bool loopback = Net::P2PIsLoopbackOnly();
    const std::vector<std::string> servers = StunServers();
    {
        std::lock_guard lock(g_stun_mutex);
        g_stun_asks.clear();
        for (const auto& s : servers) {
            StunAsk a;
            a.server = s;
            RAND_bytes(a.txn.data(), static_cast<int>(a.txn.size()));
            g_stun_asks.push_back(a);
        }
    }
    const auto own = loopback ? ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP) : decltype(::socket(0, 0, 0)){};
    if (!loopback) {
        Net::P2PSetStunHandler(&OnStun);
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
    std::string pub;
    u16 pub_port = 0;
    std::set<u16> ports;
    int answered = 0;
    {
        std::lock_guard lock(g_stun_mutex);
        for (const auto& a : g_stun_asks) {
            if (a.done) {
                ++answered;
                pub = a.mapped;
                pub_port = a.mapped_port;
                ports.insert(a.mapped_port);
            }
        }
    }
    const std::string lan = loopback ? std::string{"127.0.0.1"} : LanAddress();
    const u16 lan_port = Net::GetP2PConfiguredPort();
    {
        std::lock_guard lock(g.mutex);
        g.lan = lan;
        g.lan_port = lan_port;
        if (answered > 0) {
            g.pub = pub;
            g.pub_port = loopback ? lan_port : pub_port;
            g.strict = !loopback && ports.size() > 1;
        }
    }
    COOP_NOTE(LOG_INFO,
             "STUN: {} of {} servers answered: on the internet we are {}:{}{}; on the home "
             "network {}:{}{}",
             answered, servers.size(), pub.empty() ? "?" : pub, loopback ? lan_port : pub_port,
             ports.size() > 1 ? " (two servers saw two ports: a strict router, direct connections may fail)" : "",
             lan, lan_port, loopback ? " (the game's port is this PC only: a test)" : "");
}

// Where a friend's game should be reached from here: in the same home (the same internet address,
// or one side has none) by his home address, else by his internet address.
std::pair<std::string, u16> Reach(const Peer& p) {
    if (p.pub.empty() || g.pub.empty() || p.pub == g.pub) {
        return {p.lan, p.lan_port};
    }
    return {p.pub, p.pub_port};
}

std::pair<std::string, u16> OurAddress() {
    Net::EnsureP2PTransport();
    std::lock_guard lock(g.mutex);
    if (g.lan.empty()) {
        return {"127.0.0.1", Net::GetP2PConfiguredPort()};
    }
    return {g.lan, g.lan_port};
}

// ---- opening our router to a friend's game ------------------------------------------------------
// The user's two-PC test (2026-12-13): a Mac's summon reached this PC over the relays, but the
// Mac's game's activation, sent straight to this PC's internet address, never arrived: a home
// router lets in only what answers something sent out first, and a guest's game sends nothing
// before that activation. So each game sends first: a STUN Binding request (20 bytes) from the
// game's own port to the friend's address (Reach). The friend's game drops it (p2p_sockets.cpp
// takes anything with the STUN cookie as STUN; OnStun keeps answers only); our router now lets the
// friend's packets in, and theirs, sending to us, does the same the other way. Not on one PC
// (the game's port is this PC only there).
// Send immediately, then retry at these offsets. Keep the first two seconds of a
// summon dense and back off through the same 9.5 s window. Signaling retries separately.
constexpr int DiscoveryRetriesMs[] = {300, 600};
constexpr int SummonRetriesMs[] = {500, 1000, 1500, 2000, 3500, 5000, 6500, 8000, 9500};
constexpr s64 PunchIntervalMs = 10'000;

void PunchTo(const std::string& addr, u16 port, std::span<const int> retries_ms = {}) {
    if (addr.empty() || port == 0 || addr == "127.0.0.1" || Net::P2PIsLoopbackOnly()) {
        return;
    }
    const u32 to = Resolve(addr); // (a dotted address: no lookup)
    if (to == 0) {
        return;
    }
    const auto send = [to, port] {
        std::array<u8, 20> req{0x00, 0x01, 0x00, 0x00, 0x21, 0x12, 0xA4, 0x42};
        RAND_bytes(req.data() + 8, 12);
        Net::P2PSendRaw(req.data(), 20, to, htons(port));
    };
    send();
    for (int delay_ms : retries_ms) {
        g_worker.Post(std::chrono::milliseconds(delay_ms), send);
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
    std::string word;    // the glyph, 8 characters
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
    if (ad.revision == g.joined_revision) {
        return;
    }
    g.joined_revision = ad.revision;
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
            shadnet::MatchingRoomMemberData left;
            left.set_member_id(id);
            left.set_npid(old.name);
            left.set_join_date(old.joined_at);
            notify(NpMatching2::ORBIS_NP_MATCHING2_ROOM_EVENT_MEMBER_LEFT, std::move(left));
            old = {};
        }
        if (next) {
            auto peer = *next;
            if (const auto p = g.peers.find(peer.npid()); p != g.peers.end()) {
                const auto [addr, port] = Reach(p->second);
                peer.set_addr(addr);
                peer.set_port(port);
            }
            old = {peer.npid(), peer.join_date()};
            notify(NpMatching2::ORBIS_NP_MATCHING2_ROOM_EVENT_MEMBER_JOINED, std::move(peer));
        }
    }
}

// Called with the room locked, after admission. Only the guest's view changes its own member ID.
void SendSeatReply(const std::string& to, u64 ticket, u32 id) {
    json ack{{"kind", "seat"}, {"room", g.room.room_data().room_id()}, {"name", g.name},
             {"to", to}, {"ticket", ticket}, {"full", id == 0}, {"revision", g.hosted_revision}};
    if (id) {
        auto details = g.room;
        details.set_me_member_id(id);
        const auto bytes = details.SerializeAsString();
        ack["details"] = ToB64(reinterpret_cast<const u8*>(bytes.data()), bytes.size());
    }
    g_worker.Post(std::chrono::milliseconds(0), [ack = std::move(ack)]() mutable {
        Publish(std::move(ack));
    });
}

// The room mutex protects both the wire roster and its native member notifications.
void RemoveGuest(u32 member_id, u32 cause) {
    auto* members = g.room.mutable_members();
    const auto it = std::find_if(members->begin(), members->end(), [member_id](const auto& member) {
        return member.member_id() == member_id;
    });
    if (it == members->end() || member_id < 2 || member_id > 32) {
        return;
    }
    auto member = *it;
    members->erase(it);
    ++g.hosted_revision;
    auto* rd = g.room.mutable_room_data();
    rd->set_joined_slot_mask(rd->joined_slot_mask() & ~(1u << (member_id - 1)));
    rd->set_open_public_slots(rd->open_public_slots() + 1);
    g.room_changed = true;
    PostForLogin(g.login, std::chrono::milliseconds(40),
                 [ctx = g.ctx_id, room = rd->room_id(), member = std::move(member), cause](auto& client) {
        RaiseMemberEvent(&client, ctx, room, NpMatching2::ORBIS_NP_MATCHING2_ROOM_EVENT_MEMBER_LEFT,
                         member, cause);
    });
}

void LoseHostedRoom(u64 room, u32 cause) {
    g.rooms.erase(room);
    if (g.pending_room == room) {
        g.pending_join = g.pending_room = 0;
        g.seat_reply.reset();
    }
    if (g.joined_room != room) {
        return;
    }
    g.joined_room = g.joined_ticket = g.joined_member = 0;
    g.joined_host.clear();
    PostForLogin(g.login, std::chrono::milliseconds(0), [ctx = g.ctx_id, room, cause](auto& client) {
        RaiseMemberEvent(&client, ctx, room, NpMatching2::ORBIS_NP_MATCHING2_ROOM_EVENT_ROOM_DESTROYED,
                         {}, cause);
    });
}

void CloseHostedRoom() {
    if (!g.hosting) {
        return;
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
        g.room_guests.clear();
    }
    g.hosting = false;
    g.room.Clear();
    g.seats.clear();
    g.last_admission_ns = 0;
    g_worker.Post(std::chrono::milliseconds(0), [room, name = g.name] {
        Publish({{"kind", "room_closed"}, {"room", room}, {"name", name}});
    });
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

// A restarted process may take its original online ID once the previous ticket has left
// or expired. Check this both when showing a sign and when acting on it.
bool EligibleGuest(const std::string& sender, const std::string& name, u64 origin, s64 now) {
    if (!g.party.Accepts(sender, name, origin, now)) {
        return false;
    }
    if (!origin) {
        return true;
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
    if (host.empty() || from != host) {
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

void Dispatch(const json& m, u32 generation) {
    if (Net::PacketLogOn()) {
        Net::PacketLogLine("RELAY IN ", m.dump());
    }
    const std::string from = m.value("from", "");
    const u64 seq = m.value("seq", 0ull);
    const s64 t = m.value("t", 0ll);
    const s64 now = UnixMs();
    std::string kind = m.value("kind", "");
    std::unique_lock lock(g.mutex);
    if (generation != g_keys_gen.load(std::memory_order_relaxed)) {
        return; // The old room's packet finished decrypting during a password change.
    }
    // Our name from someone else: an earlier run of ours (this PC's address and game port, sent
    // before we started: ignored below), or a friend who chose the same name. Of two friends the
    // one who started later takes digits, before signing in (OnlineName waits for this): two
    // players under one name would never see each other.
    if (!from.empty() && from != g.me && m.value("name", "") == g.name && std::abs(now - t) <= 120'000) {
        const std::string pub = m.value("pub", "");
        const bool earlier_run = t < g.start_ms && m.value("lan", "") == g.lan &&
                                 m.value("lan_port", 0) == g.lan_port &&
                                 (pub.empty() || g.pub.empty() || pub == g.pub);
        if (!earlier_run) {
            const s64 their_start = m.value("since", 0ll);
            if (!g.name_settled && (their_start < g.start_ms || (their_start == g.start_ms && from < g.me))) {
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
    if (from.empty() || from == g.me || std::abs(now - t) > 120'000 || m.value("name", "") == g.name ||
        !g.seen.insert({from, seq}).second) {
        return; // ours (this run, or an earlier one under our name), stale, or a second copy
    }
    if (const std::string name = m.value("name", ""); !name.empty() && m.contains("lan")) {
        Peer& p = g.peers[name];
        p.account = m.value("account", 0ull);
        p.pub = m.value("pub", "");
        p.pub_port = static_cast<u16>(m.value("pub_port", 0));
        p.lan = m.value("lan", "");
        p.lan_port = static_cast<u16>(m.value("lan_port", 0));
        p.strict = m.value("strict", false);
        if (p.seen_ms == 0) {
            const auto [a, port] = Reach(p);
            PunchTo(a, port, DiscoveryRetriesMs);
            COOP_NOTE(LOG_INFO, "{} is here (reached at {}:{}{})", name, a, port,
                     p.strict ? "; a strict router: direct connections may fail" : "");
            g.announce = true; // (so a newcomer hears of us without waiting)
        }
        p.seen_ms = now;
    }
    if (kind == "seamless") {
        SeamlessNoteIn(from, g.host_from, m.value("trip", 0ull), m.value("event", ""), m.value("value", 0ll), now);
        return;
    }
    if (kind == "here" && g.hosting && m.value("guest_room", 0ull) == g.room.room_data().room_id()) {
        const auto seat = g.seats.find(from);
        if (seat != g.seats.end() && seat->second.id && seat->second.ticket == m.value("ticket", 0ull)) {
            seat->second.seen_ms = LeaseMs();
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
            if (!g.signs.count(key)) {
                COOP_NOTE(LOG_INFO, "a summon sign from {}", m.value("name", "?"));
                if (const auto it = g.peers.find(m.value("name", "")); it != g.peers.end()) {
                    const auto [a, port] = Reach(it->second);
                    PunchTo(a, port, DiscoveryRetriesMs);
                }
            }
            const auto bell = m.value("bell", "");
            auto& sign = g.signs[key];
            const bool claimed = sign.claimed && sign.from == from && sign.bell == bell;
            sign = {raw, obj, from, now, bell, claimed, m.value("name", "")};
        }
    } else if (kind == "unsign") {
        const auto it = g.signs.find(m.value("key", ""));
        if (it != g.signs.end() && it->second.from == from && it->second.bell == m.value("bell", "")) {
            g.signs.erase(it);
        }
    } else if (kind == "claim") {
        const std::string key = m.value("key", "");
        const auto bell = m.value("bell", "");
        if (key != g.my_sign_key || bell.empty() || bell != g.my_bell) {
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
        if (g.my_claim.empty()) {
            COOP_NOTE(LOG_INFO, "{} summons us", m.value("name", "?"));
            // (His game's activation is on its way to us: our router must let it in.)
            if (const auto it = g.peers.find(m.value("name", "")); it != g.peers.end()) {
                const auto [a, port] = Reach(it->second);
                PunchTo(a, port, SummonRetriesMs);
                COOP_NOTE(LOG_INFO, "opening our router to {} at {}:{}", m.value("name", "?"), a, port);
            }
        }
        if (!g.my_claim.empty()) {
            return;
        }
        g.my_claim = m.value("raw", "");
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
        g.closed_rooms[{room, name}] = now;
        if ((room == g.joined_room && name == g.joined_host) ||
            (known != g.rooms.end() && known->second.owner == name) ||
            (room == g.pending_room && g.seat_reply && name == g.pending_host)) {
            LoseHostedRoom(room, NpMatching2::ORBIS_NP_MATCHING2_EVENT_CAUSE_LEAVE_ACTION);
        }
    } else if (kind == "room") {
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
            auto& ad = g.rooms[id];
            if ((!ad.sender.empty() && (ad.sender != from || revision < ad.revision)) ||
                (id == g.joined_room && revision < g.joined_revision)) {
                return;
            }
            ad = {name, std::move(details), now, revision, from};
            if (id == g.joined_room) {
                SyncGuestMembers(id, ad);
            }
        }
    } else if (kind == "seat") {
        if (!g.pending_join || m.value("to", "") != g.me ||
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
            g.seat_reply = std::move(details);
        }
    } else if (kind == "join_request" || kind == "joined" || kind == "left") {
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
                // A restarted peer can reclaim the same name. Retire its previous ticket.
                for (auto& [sender, prior] : g.seats) {
                    if (sender != from && prior.id == id) {
                        if (const auto guest = g.room_guests.find(sender); guest != g.room_guests.end()) {
                            guest->second.at_ms = now;
                        }
                        prior.id = 0;
                        prior.seen_ms = LeaseMs();
                    }
                }
                RemoveGuest(id, NpMatching2::ORBIS_NP_MATCHING2_EVENT_CAUSE_MEMBER_DISAPPEARED);
                it = members->end();
            }
            if (it != members->end()) {
                seat.seen_ms = LeaseMs();
                SendSeatReply(from, ticket, id);
                return;
            }
            seat = {ticket, LeaseMs(), id};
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
            rd->set_open_public_slots(rd->open_public_slots() > 0 ? rd->open_public_slots() - 1 : 0);
            if (const auto p = g.peers.find(member.npid()); p != g.peers.end()) {
                const auto [a, port] = Reach(p->second);
                member.set_addr(a);
                member.set_port(port);
                members->rbegin()->set_addr(a);
                members->rbegin()->set_port(port);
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
            RemoveGuest(it->member_id(), NpMatching2::ORBIS_NP_MATCHING2_EVENT_CAUSE_LEAVE_ACTION);
        }
    }
}

json Here() {
    OurAddress();
    std::lock_guard lock(g.mutex);
    return json{{"name", g.name}, {"account", g.account}, {"lan", g.lan}, {"lan_port", g.lan_port},
                {"pub", g.pub}, {"pub_port", g.pub_port}, {"strict", g.strict}, {"since", g.start_ms}};
}

std::string RoomBlob() {
    return ToB64(reinterpret_cast<const u8*>(g.room.SerializeAsString().data()), g.room.ByteSizeLong());
}

// Sends only what changed, and who we are now and then: the public relays ration requests.
void Heartbeat() {
    s64 here_ms = 0, room_ms = 0, stun_ms = UnixMs();
    const s64 start_ms = stun_ms;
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
            std::vector<std::pair<std::string, u16>> to;
            {
                std::lock_guard lock(g.mutex);
                for (const auto& [name, p] : g.peers) {
                    if (name != g.name && p.seen_ms != 0 && now - p.seen_ms < 120'000) {
                        to.push_back(Reach(p));
                    }
                }
            }
            for (const auto& [a, port] : to) {
                PunchTo(a, port);
            }
        }
        if (now - stun_ms > 120'000) {
            stun_ms = now;
            AskStun(); // (keeps the router's mapping of the game's port alive, too)
        }
        u64 guest_room = 0, ticket = 0;
        bool here = false;
        u64 revision = 0;
        std::string details;
        {
            std::lock_guard lock(g.mutex);
            here = g.announce || now - here_ms > 30'000;
            g.announce = false;
            guest_room = g.joined_room;
            ticket = g.joined_ticket;
            const auto lease_now = LeaseMs();
            for (auto& [sender, seat] : g.seats) {
                if (seat.id && lease_now - seat.seen_ms > RoomLeaseMs) {
                    if (const auto guest = g.room_guests.find(sender); guest != g.room_guests.end()) {
                        guest->second.at_ms = now; // (gone by timeout: as a leave)
                    }
                    COOP_NOTE(LOG_INFO, "a guest of ours went unheard for {} s: the link is lost",
                             RoomLeaseMs / 1000);
                    RemoveGuest(seat.id, NpMatching2::ORBIS_NP_MATCHING2_EVENT_CAUSE_MEMBER_DISAPPEARED);
                    seat.id = 0;
                    seat.seen_ms = LeaseMs();
                }
            }
            if (g.joined_room && lease_now - g.joined_seen_ms > RoomLeaseMs) {
                COOP_NOTE(LOG_INFO, "our host's room went unheard for {} s: the link is lost",
                         RoomLeaseMs / 1000);
                LoseHostedRoom(g.joined_room, NpMatching2::ORBIS_NP_MATCHING2_EVENT_CAUSE_MEMBER_DISAPPEARED);
            }
            if (g.hosting && (g.room_changed || now - room_ms > 30'000)) {
                details = RoomBlob();
                revision = g.hosted_revision;
                g.room_changed = false;
            }
            std::erase_if(g.closed_rooms, [now](const auto& r) { return now - r.second > 120'000; });
            std::erase_if(g.rooms, [now](const auto& r) { return now - r.second.seen_ms > 90'000; });
            std::erase_if(g.signs, [now](const auto& s) { return now - s.second.seen_ms >= SignLifetimeMs; });
            std::erase_if(g.seats, [lease_now](const auto& s) {
                return !s.second.id && lease_now - s.second.seen_ms > RoomLeaseMs;
            });
            std::erase_if(g.last_sign, [now](const auto& s) { return now - s.second.second > 120'000; });
            std::erase_if(g.peers, [now](const auto& p) { return now - p.second.seen_ms > 120'000; });
            if (g.seen.size() > 4096) {
                g.seen.clear();
            }
        }
        if (here) {
            here_ms = now;
            json h = Here();
            h["kind"] = "here";
            if (guest_room) {
                h["guest_room"] = guest_room;
                h["ticket"] = ticket;
            }
            Publish(h);
        }
        if (!details.empty()) {
            room_ms = now;
            json r = Here();
            r["kind"] = "room";
            r["details"] = details;
            r["revision"] = revision;
            Publish(r);
        }
        std::this_thread::sleep_for(std::chrono::seconds(1));
    }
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

void LeaveNotice(u64 room, u64 ticket, u32 member_id, std::string name) {
    shadnet::MatchingRoomMemberData member;
    member.set_npid(name);
    member.set_member_id(member_id);
    const auto blob = member.SerializeAsString();
    Publish({{"name", name}, {"kind", "left"}, {"ticket", ticket}, {"room", room},
             {"member", ToB64(reinterpret_cast<const u8*>(blob.data()), blob.size())}});
}

// The host serializes admissions. A guest succeeds only with its own ticket and the
// member ID in the host's reply. All retries use that same ticket.
void AwaitSeat(const LoginPtr& login, u64 pkt_id, u64 room, u64 ticket, const json& request, int tries) {
    using C = ShadNet::CommandType;
    using E = ShadNet::ErrorType;
    std::optional<shadnet::CreateJoinRoomResponse> details;
    bool full = false;
    {
        std::lock_guard lock(g.mutex);
        if (g.pending_join != ticket) {
            Reply(login, C::JoinRoom, pkt_id, E::RoomMissing, {});
            return;
        }
        full = g.seat_full;
        details.swap(g.seat_reply);
        if (details || full || !tries) {
            g.pending_join = g.pending_room = 0;
        }
        if (details && !full) {
            const u32 id = details->me_member_id();
            const auto& members = details->members();
            if (id < 2 || id > 32 || std::none_of(members.begin(), members.end(), [&](const auto& m) {
                    return m.member_id() == id && m.npid() == g.name;
                })) {
                Reply(login, C::JoinRoom, pkt_id, E::Malformed, {});
                return;
            }
            for (auto& m : *details->mutable_members()) {
                if (const auto p = g.peers.find(m.npid()); p != g.peers.end()) {
                    const auto [addr, port] = Reach(p->second);
                    m.set_addr(addr);
                    m.set_port(port);
                }
            }
            g.joined_members.fill({});
            for (const auto& m : members) {
                if (m.member_id() < g.joined_members.size()) {
                    g.joined_members[m.member_id()] = {m.npid(), m.join_date()};
                }
            }
            g.joined_delivered = false;
            g.joined_revision = g.seat_revision;
            g.joined_room = g.last_joined_room = room;
            g.host_from = std::move(g.seat_from);
            g.host_name = g.pending_host;
            g.joined_member = id;
            g.joined_ticket = ticket;
            g.joined_host = g.pending_host;
            g.joined_seen_ms = LeaseMs();
        }
    }
    if (full || (!details && !tries)) {
        // Retire the ticket in either case. A resent request still on a relay must not take a
        // slot the host frees later, after this guest has given up.
        LeaveNotice(room, ticket, 0, request.at("name").get<std::string>());
        COOP_NOTE(LOG_INFO, "joining room {:#x} failed: {}", room,
                  full ? "the room is full" : "no seat from the host over the relays in 16 s");
        Reply(login, C::JoinRoom, pkt_id, full ? E::RoomFull : E::RoomMissing, {});
    } else if (details) {
        shadnet::JoinRoomReply rep;
        rep.set_room_id(room);
        rep.set_member_id(details->me_member_id());
        rep.set_max_slots(details->room_data().max_slot());
        rep.set_flags(details->room_data().flags());
        rep.set_cur_members(static_cast<u32>(details->members_size()));
        rep.mutable_details()->Swap(&*details);
        PostForLogin(login, std::chrono::milliseconds(60), [room, ticket, pkt_id, body = Blob(rep)](auto& client) {
            bool joined;
            {
                std::lock_guard lock(g.mutex);
                joined = g.joined_room == room && g.joined_ticket == ticket;
            }
            if (client.onAsyncReply) {
                if (joined) {
                    COOP_NOTE(LOG_INFO, "we have a seat in room {:#x}: the game joins it", room);
                    client.onAsyncReply(C::JoinRoom, pkt_id, E::NoError, body);
                    std::lock_guard lock(g.mutex);
                    if (g.joined_room == room && g.joined_ticket == ticket) {
                        g.joined_delivered = true;
                        if (const auto ad = g.rooms.find(room); ad != g.rooms.end()) {
                            SyncGuestMembers(room, ad->second);
                        }
                    }
                } else {
                    client.onAsyncReply(C::JoinRoom, pkt_id, E::RoomMissing, {});
                }
            }
        });
    } else {
        if (tries % 8 == 0) {
            Publish(request);
        }
        PostForLogin(login, std::chrono::milliseconds(250), [login, pkt_id, room, ticket, request, tries](auto&) {
            AwaitSeat(login, pkt_id, room, ticket, request, tries - 1);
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
    const std::string word = req.contains("SummonWord") && req["SummonWord"].is_string() ? req["SummonWord"].get<std::string>() : "";
    const std::string sword = sign.contains("SummonWord") && sign["SummonWord"].is_string() ? sign["SummonWord"].get<std::string>() : "";
    if (!word.empty() && word != sword) {
        return false;
    }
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

std::string Summon(const std::string& route, const std::string& body) {
    const json req = json::parse(body, nullptr, false);
    if (!req.is_object()) {
        return R"({"ResKind":1,"MessageId":""})";
    }
    const std::string key = req.value("SessionId", "") + ":" + std::to_string(req.value("UserId", 0ll));
    if (route == "create") {
        std::string claim, bell;
        bool send = false;
        bool first_delivery = false;
        {
            std::lock_guard lock(g.mutex);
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
                g.my_bell = g.me + "/" + std::to_string(++g.next_bell);
                g.my_claim.clear();
                const auto field = [&](const char* k) {
                    return req.contains(k) && !req[k].is_null() ? req[k].dump() : std::string{"-"};
                };
                COOP_NOTE(LOG_INFO, "{} (area {} region {} channel {} type {})",
                          retry ? "summon timed out, advertising again" : "our sign is down",
                          field("AreaId"), field("AreaRegionId"), field("ChannelId"), field("SummonType"));
            }
            bell = g.my_bell;
            send = fresh || UnixMs() - g.sign_sent_ms >= SignRefreshMs;
            g.my_sign_key = key;
            if (send) {
                g.sign_sent_ms = UnixMs();
            }
            claim = g.my_claim;
        }
        if (send && claim.empty()) {
            json s = Here();
            s["kind"] = "sign";
            s["bell"] = bell;
            s["raw"] = body;
            Publish(s);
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
            const s64 now = UnixMs();
            // (Read once: the match and the sign's shown place agree. A rejoin: our last partner's
            // sign only, another group's sign under the same password is not his.)
            // (Inside a Chalice Dungeon the rejoin keeps the game's area match, the same dungeon,
            // and takes our partner's sign only.)
            const bool rejoin = RejoinAnyArea();
            const u64 origin = g_rejoin_origin;
            const bool any_area = rejoin && !g_rejoin_same_area;
            for (const auto& [k, s] : g.signs) {
                if (now - s.seen_ms < SignLifetimeMs && s.obj.value("UserId", 0ll) != req.value("UserId", -1ll) &&
                    s.obj.value("SessionId", "") != req.value("SessionId", "") && !s.claimed &&
                    (!rejoin || EligibleGuest(s.from, s.name, origin, now)) &&
                    Matches(req, s.obj, any_area)) {
                    std::string shown = ForSearch(s.raw);
                    // (A rejoin: the sign as if put down in the searcher's own area and region and
                    // where he stands, so his game takes it whatever lamp the guest rang from.)
                    if (any_area) {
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
            if (any_area && now - told_ms >= 10'000) {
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
        std::string target, bell;
        {
            std::lock_guard lock(g.mutex);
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
                if (RejoinAnyArea() && !EligibleGuest(sign.from, sign.name, g_rejoin_origin, UnixMs())) {
                    target.clear();
                } else {
                    sign.claimed = true;
                    bell = sign.bell;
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
            for (int i = 0; i < 3; ++i) {
                g_worker.Post(std::chrono::milliseconds(300 * i), [c] { Publish(c); });
            }
            COOP_NOTE(LOG_INFO, "we summon {}", target);
            {
                std::lock_guard lock(g.mutex);
                if (const auto s = g.signs.find(target); s != g.signs.end()) {
                    if (const auto it = g.peers.find(s->second.name); it != g.peers.end()) {
                        const auto [a, port] = Reach(it->second);
                        PunchTo(a, port, SummonRetriesMs);
                    }
                }
            }
        } else {
            COOP_NOTE(LOG_WARNING, "the summoned sign is not known here");
        }
        return R"({"ResKind":0,"MessageId":"SummonDataSummonResponse"})";
    }
    if (route == "delete") {
        std::string was, bell;
        {
            std::lock_guard lock(g.mutex);
            was = g.my_sign_key;
            bell = std::move(g.my_bell);
            g.my_bell.clear();
            g.my_claim.clear();
            g.my_sign_key.clear();
            g.sign_sent_ms = 0;
        }
        if (!was.empty()) {
            json u = Here();
            u["kind"] = "unsign";
            u["bell"] = bell;
            u["key"] = was;
            Publish(u);
        }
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

// Invoked once on the startup worker after the relay threads are running.
// The verified snapshot contains arrays of 124 strings like "0x1d".
void LoadCommunityGlyphs() {
    try {
        const auto data = ReadCatalog();
        if (data.empty()) {
            COOP_NOTE(LOG_WARNING, "community glyphs unavailable (download or checksum failed)");
            return;
        }
        const json root = json::parse(data);
        Catalog catalog;
        for (const char* category : {"farming", "equipment", "bloodgems"}) {
            for (const auto& row : root.at(category)) {
                const auto word = Lower(row.at("glyph").get<std::string>());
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
        const auto size = catalog.size();
        {
            std::lock_guard lock(g_dungeon_mutex);
            g_catalog = std::move(catalog);
        }
        g_dungeon_ready.notify_all();
        COOP_NOTE(LOG_INFO, "community glyphs: {} layouts loaded, item availability checked at search", size);
    } catch (const std::exception&) {
        COOP_NOTE(LOG_WARNING, "community glyphs unavailable (catalog load failed)");
    }
}

// Build only the requested answer. No save writes, public advertisements,
// random joins or copying the catalog into friends_dungeons.json.
Dungeon CommunityDungeonLocked(u64 id, const CommunitySlot& slot) {
    const auto& [glyph, layout] = slot;
    Dungeon d;
    d.id = id;
    d.word = glyph;
    d.owner = "Community";
    d.made_ms = UnixMs();
    d.form = ToB64(layout.form.data(), layout.form.size());
    // Imported layouts have no server-side ritual data. Use the neutral
    // channel metadata, including for false-depth dungeons.
    d.fields = {{"FixedOrGeneral", 0}, {"HolyGrailTypeId", 0},
                {"RitualLevel", 0}, {"SubFeatureFlag", 0},
                {"WishMaterialList", json::array()}};
    return d;
}

std::optional<Dungeon> LookupGlyph(const std::string& word, const std::string& name) {
    using namespace std::chrono_literals;
    if (word.size() != 8) {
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
        const auto it = g_catalog.find(CommunityId(word));
        if (it == g_catalog.end() || it->second.word != word) {
            return false;
        }
        if (Glyphs::Available(word, it->second.layout.goods)) {
            found = CommunityDungeonLocked(it->first, it->second);
        }
        return true;
    };
    if (resolved()) {
        return found;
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
                    const auto slot = g_catalog.find(id);
                    if (slot == g_catalog.end() ||
                        !Glyphs::Available(slot->second.word, slot->second.layout.goods)) {
                        continue; // Never mark a saved community altar lost.
                    }
                    if (details) {
                        out["ChannelList"].push_back(EntryOf(CommunityDungeonLocked(id, slot->second), me, now));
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

// The in-game VR page's values (its Co-op tab): vr.ini's, and the page's changes this run.
std::mutex g_page_mutex;
std::map<std::string, std::string> g_page;

} // namespace

std::string PageValue(const std::string& key) {
    std::lock_guard lock(g_page_mutex);
    if (const auto it = g_page.find(key); it != g_page.end()) {
        return it->second;
    }
    const auto value = VR::Ini::ValueOf(IniText(), key);
    if (key == "friends_coop")
        return VR::Ini::FriendsCoopOn(value.value_or("1")) ? "1" : "0";
    return value.value_or("");
}

std::string SetPageValue(const std::string& key, const std::string& value) {
    {
        std::lock_guard lock(g_page_mutex);
        g_page[key] = value;
    }
    if (key == "friends_coop") {
        return Enabled() == (value == "1") ? std::string{}
                                           : std::string{"Co-op with friends changes at the next start."};
    }
    if (key != "friends_password") {
        return {};
    }
    if (PageValue("friends_coop") == "0") {
        return "Password saved. Co-op with friends is off in settings.";
    }
    bool live = false;
    {
        std::lock_guard lock(g.mutex);
        live = g.started;
    }
    if (!live) {
        return value.empty() ? std::string{} : std::string{"Co-op with friends uses it from the next start."};
    }
    if (Normalized(value).empty()) {
        return "This game keeps the old password; co-op with friends ends at the next start.";
    }
    Rekey(value);
    return "Friends who type this password find you now.";
}

bool Enabled() {
    static const bool on = !Setting("BBVR_FRIENDS_PASSWORD", "friends_password").empty();
    return on;
}

void Start() {
    {
        std::lock_guard lock(g.mutex);
        if (g.started || !Enabled()) {
            return;
        }
        g.started = true;
        {
            std::lock_guard keys_lock(g_keys_mutex);
            g_keys_now = DeriveKeys(Setting("BBVR_FRIENDS_PASSWORD", "friends_password"));
        }
        // (letters, digits, - and _ only, as the launcher's name box: it is the online ID)
        g.name.clear();
        for (const char c : Setting("BBVR_FRIENDS_NAME", "friends_name")) {
            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                c == '-' || c == '_') {
                g.name += c;
            }
        }
        if (g.name.size() < 3) {
            // A process restart must present the same online ID to the waiting host.
            // Only the four display digits leave the machine.
            auto machine = Env("COMPUTERNAME");
            if (machine.empty()) {
                machine = Env("HOSTNAME");
            }
            const auto& profile = Common::FS::GetUserPath(Common::FS::PathType::UserDir);
            const auto seed = machine + "/" + Common::FS::PathToUTF8String(profile);
            g.name = fmt::format("Hunter{:04}", Fnv64(seed) % 10000);
        }
        g.name.resize(std::min<size_t>(g.name.size(), 16));
        g.name_typed = g.name;
        g.start_ms = UnixMs();
        SetName(g.name);
        std::array<u8, 8> me{};
        RAND_bytes(me.data(), static_cast<int>(me.size()));
        g.me = Hex(me.data(), me.size());
        std::string list = Setting("BBVR_FRIENDS_RELAYS", "friends_relays");
        if (list.empty()) {
            list = "https://ntfy.sh,wss://broker.emqx.io:8084/mqtt,wss://test.mosquitto.org:8081/mqtt";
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
    std::thread([] {
        AskStun();
        for (auto& r : g_relays) {
            std::thread(RelaySender, r.get()).detach();
            std::thread(r->mqtt ? MqttRun : NtfyRun, r.get()).detach();
        }
        std::thread(Heartbeat).detach();
        // On unless friends_glyphs=0 (the user, 2026-12-14: "can we make that ON by default?").
        if (Setting("BBVR_FRIENDS_GLYPHS", "friends_glyphs") != "0") {
            LoadCommunityGlyphs();
        }
    }).detach();
    COOP_NOTE(LOG_INFO,
             "co-op with a password, no server: we are '{}' (game user {}), room {}..., {} "
             "relay(s), our service at {}",
             g.name, g.game_user, KeysNow().topic.substr(0, 6), g_relays.size(), g.service_base);
}

const std::string& OnlineName() {
    // Sign-in waits until 4 s after the start, so a friend already under our name is heard first
    // (Dispatch: the later one takes digits); then the name stays.
    for (;;) {
        {
            std::lock_guard lock(g.mutex);
            if (g.name_settled || UnixMs() - g.start_ms >= 4000) {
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
            g.pending_room = req.room_id();
            g.seat_full = false;
            g.seat_reply.reset();
        }
        auto j = Here();
        j["kind"] = "join_request";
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
        shadnet::MatchingRoomMemberData me;
        u64 ticket = 0;
        {
            std::lock_guard lock(g.mutex);
            if (g.hosting && g.room.room_data().room_id() == req.room_id()) {
                CloseHostedRoom();
            } else if (g.pending_room == req.room_id() || g.joined_room == req.room_id()) {
                me.set_npid(g.name);
                me.set_member_id(g.joined_member);
                me.set_account_id(g.account);
                g.joined_room = 0;
                g.joined_member = 0;
                ticket = g.pending_join ? g.pending_join : g.joined_ticket;
                g.pending_room = g.pending_join = g.joined_ticket = 0;
                g.seat_reply.reset();
            }
        }
        if (ticket) {
            LeaveNotice(req.room_id(), ticket, me.member_id(), me.npid());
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
            if (const auto it = g.peers.find(req.target_npid()); it != g.peers.end()) {
                const auto [a, port] = Reach(it->second);
                rep.set_target_npid(req.target_npid());
                rep.set_target_ip(a);
                rep.set_target_port(port);
                found = true;
            }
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
void NoteDirectMember(u64 room, u32 member) {
    std::lock_guard lock(g.mutex);
    if (room && room == g.joined_room && member == 1) {
        g.joined_seen_ms = LeaseMs();
    } else if (g.hosting && room == g.room.room_data().room_id() && member >= 2) {
        for (auto& [sender, seat] : g.seats) {
            if (seat.id == member) {
                seat.seen_ms = LeaseMs();
                return;
            }
        }
    }
}

void SendSeamlessNote(const std::string& event, s64 value) {
    if (!Enabled()) {
        return;
    }
    std::string name;
    {
        std::lock_guard lock(g.mutex);
        name = g.name;
    }
    // Three copies a second apart under one trip number (a relay may drop one; the receiver keeps
    // one, and a second trip to the same lamp soon after is a note of its own).
    static std::atomic<u64> trips{0};
    const u64 trip = (static_cast<u64>(UnixMs()) << 8) + (trips.fetch_add(1) & 0xFF);
    for (int i = 0; i < 3; ++i) {
        g_worker.Post(std::chrono::milliseconds(1000 * i), [event, value, name, trip] {
            Publish({{"kind", "seamless"}, {"name", name}, {"event", event}, {"value", value}, {"trip", trip}});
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
    // These fields also identify the host for live room updates. If a new session has
    // already joined, keep its transport and discard only remembered recovery state.
    if (!g.joined_room) {
        g.last_joined_room = 0;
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
    }
    return g.party.Prepare(room);
}

RejoinPresence DisconnectPresence(u64 origin, const RejoinLinks& links) {
    std::lock_guard lock(g.mutex);
    const auto& expected = g.party.lost_guests;
    if (!origin || origin != g.party.lost_room || !g.hosting || !links.room || links.room == origin ||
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
        result.complete &= seen > 0 && seen >= g.last_admission_ns;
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

void SignIn(const std::shared_ptr<ShadNet::ShadNetClient>& client) {
    auto login = std::make_shared<Login>(client);
    {
        std::lock_guard lock(g.mutex);
        g.login = login;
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
    const auto room = g.pending_join ? g.pending_room : g.joined_room;
    const auto ticket = g.pending_join ? g.pending_join : g.joined_ticket;
    const auto member = g.joined_member;
    const auto name = g.name;
    const auto sign = g.my_sign_key;
    const auto bell = g.my_bell;
    g.pending_room = g.pending_join = g.joined_ticket = 0;
    g.seat_reply.reset();
    g.login.reset();
    g_rejoin_any_until.store(0, std::memory_order_relaxed);
    {
        std::lock_guard notes_lock(g_notes_mutex);
        g_notes.clear();
        g_notes_seen.clear();
    }
    g_logout_count.fetch_add(1, std::memory_order_relaxed);
    g.ctx_id = 0;
    CloseHostedRoom();
    g.joined_room = 0;
    g.joined_host.clear();
    g.host_from.clear();
    g.host_name.clear();
    g.party = {};
    g.last_joined_room = 0;
    g.joined_member = 0;
    g.my_claim.clear();
    g.my_bell.clear();
    g.my_sign_key.clear();
    g.signs.clear();
    g.rooms.clear();
    g.announce = true;
    lock.unlock();
    if (room && ticket) {
        LeaveNotice(room, ticket, member, name);
    }
    if (!bell.empty()) {
        Publish({{"kind", "unsign"}, {"key", sign}, {"bell", bell}, {"name", name}});
    }
}

} // namespace Libraries::Np::Friends
