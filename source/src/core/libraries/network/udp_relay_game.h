// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <chrono>
#include <fstream>
#include <string>
#include <string_view>

#include "direct_route.h"
#include "relay_clock.h"
#include "udp_relay_auto.h"

namespace Libraries::Net::UdpRelay {

using Endpoint = Direct::Endpoint;

// The PC's clock, corrected by the signalling relay's time when it is wrong (relay_clock.h): the
// relay answers nothing to a stamp more than 30 s off its own.
inline std::int64_t WallSeconds() {
    return RelayClock::Seconds();
}

struct Grant {
    std::string name;
    Byte side{};
    Id id{};
    Key auth{}, seed{};
    ~Grant() {
        OPENSSL_cleanse(auth.data(), auth.size());
        OPENSSL_cleanse(seed.data(), seed.size());
    }
};

// Everyone else in a party of four (host + 3 guests: VR::Coop::MaxGuests), and
// one more: when a partner's game crashes, the old seat stays reserved for up to
// two minutes, and the same friend may come back beside it as a new player. (The
// room has five seats, and the relay server lets a player hold one old link more.)
inline constexpr size_t MaxPartners = 4;

struct Invitations {
    Endpoint server{};
    Key server_key{};
    bool Auto() const { return server_key != Key{}; }
    std::int64_t expires{};
    std::string owner;
    std::array<Grant, MaxPartners> grants{};

    bool Profile(Bytes b, bool local_only) {
        // The public profile contains just a pinned server key and IPv4 endpoint.
        if (b.size() == 42 && !std::memcmp(b.data(), "BBA1", 4)) {
            const unsigned port = (unsigned(b[8]) << 8) | b[9];
            std::memcpy(&server.ip, b.data() + 4, 4);
            std::memcpy(&server.port, b.data() + 8, 2);
            std::memcpy(server_key.data(), b.data() + 10, 32);
            expires = std::numeric_limits<std::int64_t>::max();
            return Auto() && !Direct::Virtual(server.ip) && b[4] && b[4] < 224 &&
                   (port >= 1024 || port == 443) &&
                   (!local_only || (b[4] == 127 && !b[5] && !b[6] && b[7] == 1));
        }
        return false;
    }

    // Read once at Friends startup, never from a socket or rendering thread.
    bool Load(const char* path, std::int64_t wall, bool local_only) {
        constexpr size_t header = 34, record = 97;
        if (!path || !*path || wall <= 0)
            return false;
        std::ifstream input(path, std::ios::binary);
        if (!input)
            return false;
        struct File {
            std::array<Byte, header + MaxPartners * record + 1> data{};
            ~File() { OPENSSL_cleanse(data.data(), data.size()); }
        } file;
        auto& b = file.data;
        input.read(reinterpret_cast<char*>(b.data()), b.size());
        const size_t size = input.gcount();
        if (!input.eof() || input.bad())
            return false;
        if (size == 42)
            return Profile(Bytes(b.data(), size), local_only);
        if (size < header + record || size > header + MaxPartners * record ||
            (size - header) % record != 0 ||
            std::memcmp(b.data(), "BBC1", 4))
            return false;
        Seq until = 0;
        for (size_t i = 4; i < 12; ++i)
            until = (until << 8) | b[i];
        const unsigned port = (unsigned(b[16]) << 8) | b[17];
        if (until <= Seq(wall) || until - Seq(wall) > 21660 || !b[12] || b[12] >= 224 ||
            (local_only && (b[12] != 127 || b[13] || b[14] || b[15] != 1)) ||
            (port < 1024 && port != 443))
            return false;
        expires = static_cast<std::int64_t>(until);
        std::memcpy(&server.ip, b.data() + 12, 4);
        std::memcpy(&server.port, b.data() + 16, 2);
        const auto name = [&](size_t at) {
            std::string s;
            for (size_t i = 0; i < 16; ++i) {
                const char c = char(b[at + i]);
                if (!c)
                    continue;
                if (s.size() != i || !((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
                                       (c >= 'A' && c <= 'Z') || c == '_' || c == '-'))
                    return std::string{};
                s += c;
            }
            return s;
        };
        owner = name(18);
        if (owner.size() < 3 || Direct::Virtual(server.ip))
            return false;
        for (size_t i = 0; i < (size - header) / record; ++i) {
            const size_t at = header + i * record;
            auto& g = grants[i];
            g.name = name(at);
            g.side = b[at + 16];
            std::memcpy(g.id.data(), b.data() + at + 17, 16);
            std::memcpy(g.auth.data(), b.data() + at + 33, 32);
            std::memcpy(g.seed.data(), b.data() + at + 65, 32);
            if (g.name.size() < 3 || g.name == owner || g.side > 1 || g.id == Id{} ||
                g.seed == Key{} || g.auth == Key{} || g.seed == g.auth)
                return false;
            for (size_t j = 0; j < i; ++j) {
                const auto& other = grants[j];
                if (g.name == other.name || g.id == other.id || g.seed == other.seed ||
                    g.auth == other.auth || g.auth == other.seed || g.seed == other.auth)
                    return false;
            }
        }
        return true;
    }
};

// Only the Friends heartbeat publishes these, from an accepted summon or a
// current host-confirmed guest pair. IDs are random per-process, not display names.
struct Candidate {
    Endpoint peer{};
    std::string me, other, scope;
    Seq revision{};
    bool continuation_only{}; // No fresh capability announcement from this guest.
    Key public_key{};
};

struct Ticket {
    Id id{};
    Key auth{}, content{};
    ~Ticket() {
        OPENSSL_cleanse(auth.data(), auth.size());
        OPENSSL_cleanse(content.data(), content.size());
    }

    bool Derive(const Grant& grant, const Candidate& c) {
        if (c.me.size() != 16 || c.other.size() != 16 || c.me == c.other || c.scope.empty() ||
            c.scope.size() > 96)
            return false;
        std::array<Byte, 132> context{'B', 'B', 'R', '3'};
        const auto& first = grant.side ? c.other : c.me;
        const auto& second = grant.side ? c.me : c.other;
        std::memcpy(context.data() + 4, first.data(), 16);
        std::memcpy(context.data() + 20, second.data(), 16);
        std::memcpy(context.data() + 36, c.scope.data(), c.scope.size());
        Key hash{};
        if (!Digest(grant.seed, Bytes(context.data(), 36 + c.scope.size()), hash))
            return false;
        std::copy_n(hash.begin(), id.size(), id.begin());
        std::array<Byte, 28> label{};
        std::memcpy(label.data(), "BBVR-slot-v1", 12);
        std::memcpy(label.data() + 12, id.data(), id.size());
        if (!Digest(grant.auth, label, auth))
            return false;
        std::memcpy(label.data(), "BBVR-data-v1", 12);
        return Digest(grant.seed, label, content);
    }
};

class GameRoutes {
    // The socket owner keeps the game's logical address and the last
    // confirmed path with the cipher across a same-ticket roster gap.
    // Discovery only shares the pointer. It never reads mutable route state.
    enum class Path { Unknown, Direct, Relay };
    struct Session {
        Session(const Grant& g, const Ticket& t, Endpoint peer)
            : client(t.id, g.side, t.auth, t.content, Client::Handoff::Coordinated), target(peer) {}
        Client client;
        Endpoint target;
        Path path{Path::Unknown};
    };

    struct Link {
        Link(const Grant& g, const Ticket& t, const Candidate& c, const Link* previous)
            : grant(g), id(t.id), candidate(c),
              session(previous ? previous->session : std::make_shared<Session>(g, t, c.peer)) {}

        const Grant grant;
        Admission admission;
        const Id id;
        const Candidate candidate;
        std::atomic<Seq> preferred{Pack(candidate.peer)};
        const std::shared_ptr<Session> session;
        std::atomic<bool> active{}, retired{};
        std::int64_t first{-1}, next_request{}, started{-1}, lost{-1};
        bool abandoned{}, attempted{};
        std::int64_t healthy_until{};
        void DirectReply(std::int64_t now) {
            if (started >= 0)
                session->client.Pause();
            session->path = Path::Direct;
            healthy_until = now + 3000;
            next_check = now + 1400;
            check_until = 0;
            started = lost = -1;
            abandoned = false;
        }
        std::int64_t next_check{}, check_until{}, next_reply{};
        Id challenge{};

        // A distinct STUN-shaped attribute keeps checks out of virtual ports.
        // Only an echo of our own random challenge proves both directions.
        using Check = std::array<Byte, 60>;
        Check MakeCheck(const Id& nonce, Byte side, bool response) const {
            Check b{0, 1, 0, 40, 0x21, 0x12, 0xa4, 0x42};
            std::memcpy(b.data() + 8, id.data(), 12);
            b[20] = 0xc0;
            b[21] = 0xbd;
            b[23] = 36;
            b[24] = side;
            b[25] = Byte(response);
            std::memcpy(b.data() + 28, nonce.data(), 16);
            Key mac{};
            if (!Digest(grant.seed, Bytes(b.data(), 44), mac))
                return {};
            std::memcpy(b.data() + 44, mac.data(), 16);
            return b;
        }

        void CheckDirect(std::int64_t now, auto& send) {
            if (now < next_check)
                return;
            next_check = now + (abandoned ? 5000 : 500);
            if (now >= check_until) {
                if (RAND_bytes(challenge.data(), challenge.size()) != 1)
                    return;
                check_until = now + 1500;
            }
            auto b = MakeCheck(challenge, grant.side, false);
            if (b[1])
                send(session->target, Bytes(b));
        }

        void Request(std::int64_t wall, auto& send) const {
            std::array<Byte, 61> packet{'B', 'B', 'I', '1'};
            std::memcpy(packet.data() + 4, grant.id.data(), 16);
            packet[20] = grant.side;
            std::memcpy(packet.data() + 21, id.data(), 16);
            for (size_t i = 0; i < 8; ++i)
                packet[44 - i] = Byte(Seq(wall) >> (8 * i));
            Key mac{};
            if (Digest(grant.auth, Bytes(packet.data(), 45), mac)) {
                std::copy_n(mac.begin(), 16, packet.begin() + 45);
                send(Bytes(packet));
            }
        }
    };
    struct Slot {
        std::shared_ptr<Link> published;
        // Discovery owner only. Never publish a retired Link again. Only
        // the same authenticated session may resume after a roster gap.
        std::shared_ptr<Link> parked;
        // One receive owner. No shared_ptr operations on ordinary direct sends.
        std::shared_ptr<Link> rx;
        std::atomic<bool> changed{}, selected{};
        std::atomic<unsigned> senders{};
        std::atomic<Seq> endpoint{}, revision{};
        std::atomic<bool> echo{};
        // The relay was asked for 30 s and never answered this link (for one note in coop.txt).
        std::atomic<bool> unanswered{};
        bool Current(const Link& l) const {
            return !l.retired.load() && l.candidate.revision == revision.load();
        }
        // Never restart a cipher counter under a previously used ticket.
        std::array<Id, 256> used{};
        size_t count{};
    };
    Invitations invitations;
    Automatic device;
    // Names only change under the Friends mutex. Links have immutable copies.
    std::array<std::string, MaxPartners> partners{};
    std::array<Slot, MaxPartners> slots;
    std::atomic<bool> enabled{};
    bool prefer_relay{}; // Immutable after configuration. For a two-sided playtest only.
    std::int64_t last_poll{-50};
    static Seq Pack(Endpoint endpoint) { return (Seq(endpoint.ip) << 16) | endpoint.port; }
    // The service's current IPv4 endpoint. It starts as the configured one.
    // A name lookup (Locate) may offer another address for the same pinned
    // key and port. Only the socket owner adopts it, and only while no link
    // asks for, uses or drains the relay, so one exchange never spans two.
    std::atomic<Seq> server{}, located{};
    std::atomic<bool> locating{};

public:
    enum class Result { Direct, Sent, Failed };
    bool Configure(const char* path, std::int64_t wall, bool local_only, bool test = false) {
        Invitations parsed;
        if (enabled.load() || !parsed.Load(path, wall, local_only))
            return false;
        return Enable(std::move(parsed), test);
    }
    bool ConfigureProfile(Bytes profile, bool local_only, bool test = false) {
        Invitations parsed;
        return !Enabled() && parsed.Profile(profile, local_only) && Enable(std::move(parsed), test);
    }

private:
    bool Enable(Invitations parsed, bool test) {
        if (parsed.Auto() && !device.Start(parsed.server_key))
            return false;
        invitations = std::move(parsed);
        for (size_t i = 0; i < partners.size(); ++i)
            partners[i] = invitations.grants[i].name;
        prefer_relay = test;
        server.store(Pack(invitations.server));
        enabled.store(true, std::memory_order_release);
        return true;
    }

public:
    bool Enabled() const { return enabled.load(std::memory_order_acquire); }
    const Invitations& Config() const { return invitations; }
    Endpoint Server() const {
        const Seq at = server.load();
        return {std::uint32_t(at >> 16), std::uint16_t(at)};
    }
    // Any thread but the socket owner. The caller has checked that the
    // address is a public unicast one. Never changes the key or the port.
    void Locate(std::uint32_t ip) {
        if (Enabled() && ip)
            located.store(Pack({ip, invitations.server.port}));
    }
    // A first lookup is under way: hold a relay attempt back for it, briefly.
    void Locating(bool pending) { locating.store(pending); }
    const Key& PublicKey() const { return device.pub; }
    const std::string& Partner(size_t i) const { return partners[i]; }
    void Assign(size_t i, const std::string& name) {
        if (invitations.Auto() && partners[i] != name) {
            slots[i].revision.fetch_add(1);
            partners[i] = name;
        }
    }
    Seq Revision(size_t i) const { return slots[i].revision.load(); }
    bool Selected(size_t i) const { return slots[i].selected.load(); }
    bool Unanswered(size_t i) const { return slots[i].unanswered.load(); }

    // Withdraw immediately, including snapshots captured under the Friends
    // lock but still being prepared outside it on the discovery worker.
    void Invalidate(std::string_view name = {}) {
        if (!Enabled())
            return;
        for (size_t i = 0; i < slots.size(); ++i) {
            if (name.empty() || partners[i] == name)
                slots[i].revision.fetch_add(1);
        }
    }

    // Signaling has already verified the endpoint, connection and timestamp.
    // No crypto or lock acquisition under the signaling mutex.
    void NativeEcho(Endpoint from) {
        if (!Enabled() || prefer_relay)
            return;
        for (auto& slot : slots) {
            if (slot.endpoint.load() == Pack(from) && !slot.selected.load())
                slot.echo.store(true);
        }
    }

    static bool IsCheck(Bytes b) {
        return b.size() == 60 && b[20] == 0xc0 && b[21] == 0xbd &&
               !std::memcmp(b.data(), "\x00\x01\x00\x28\x21\x12\xa4\x42", 8);
    }

    void OnCheck(Endpoint source, Bytes b, std::int64_t now, auto&& send) {
        if (!IsCheck(b))
            return;
        for (auto& slot : slots) {
            if (!slot.rx || !slot.Current(*slot.rx))
                continue;
            auto& l = *slot.rx;
            if (l.session->target != source || std::memcmp(b.data() + 8, l.id.data(), 12))
                continue;
            Id nonce;
            std::memcpy(nonce.data(), b.data() + 28, 16);
            const bool response = b[25] != 0;
            const auto expected = l.MakeCheck(nonce, l.grant.side ^ 1, response);
            if (CRYPTO_memcmp(expected.data(), b.data(), b.size()))
                return;
            if (response) {
                if (now < l.check_until && nonce == l.challenge && !l.active.load()) {
                    l.DirectReply(now);
                }
            } else if (now >= l.next_reply) {
                l.next_reply = now + 200;
                auto reply = l.MakeCheck(nonce, l.grant.side, true);
                if (reply[1])
                    send(source, Bytes(reply));
            }
            return;
        }
    }

    // Single writer on the discovery worker, never called from Send/Poll.
    void Update(std::array<Candidate, MaxPartners> peers, std::int64_t wall) {
        if (!Enabled())
            return;
        // Two partners at one address cannot be told apart: neither gets a
        // route, and the others keep theirs. (A free place has no address.)
        std::array<bool, MaxPartners> drop{};
        drop.fill(wall >= invitations.expires);
        for (size_t i = 0; i < peers.size(); ++i)
            for (size_t j = 0; j < i; ++j)
                if (peers[i].peer.ip && peers[i].peer == peers[j].peer)
                    drop[i] = drop[j] = true;
        for (size_t i = 0; i < peers.size(); ++i)
            if (drop[i])
                peers[i] = {};
        for (size_t i = 0; i < slots.size(); ++i) {
            auto& slot = slots[i];
            auto old = std::atomic_load(&slot.published);
            auto& p = peers[i];
            if (invitations.Auto() && p.continuation_only) {
                const auto& prior = old ? old : slot.parked;
                if (prior && prior->candidate.revision == p.revision)
                    p.public_key = prior->candidate.public_key;
            }
            const bool valid = p.revision == slot.revision.load() && p.peer.ip && p.peer.port &&
                               p.peer != Server() && !partners[i].empty() &&
                               (!invitations.Auto() || p.public_key != Key{});
            if (valid && old && slot.Current(*old) && old->candidate.scope == p.scope &&
                old->candidate.me == p.me && old->candidate.other == p.other &&
                old->candidate.public_key == p.public_key) {
                old->preferred.store(Pack(p.peer));
                continue;
            }
            if (old) {
                old->retired.store(true);
                std::atomic_store(&slot.published, std::shared_ptr<Link>{});
                slot.changed.store(true);
                slot.parked = std::move(old);
            }
            if (wall >= invitations.expires ||
                (slot.parked && slot.parked->candidate.revision != slot.revision.load()))
                slot.parked.reset();
            if (!valid)
                continue;
            Grant g = invitations.grants[i];
            if (invitations.Auto()) {
                if (!Automatic::Identify(p.public_key, g.id) || g.id == device.fingerprint)
                    continue;
                g.side = Byte(g.id < device.fingerprint);
                g.name = partners[i];
                g.auth = device.auth;
                if (!device.Agree(p.public_key, "BBVR-auto-peer-v1", g.side != 0, g.seed))
                    continue;
            }
            Ticket t;
            if (!t.Derive(g, p))
                continue;
            const bool resume = slot.parked && slot.parked->id == t.id &&
                                slot.parked->candidate.revision == p.revision;
            if (!resume) {
                const bool spent = std::any_of(slots.begin(), slots.end(), [&](const Slot& s) {
                    const auto end = s.used.begin() + s.count;
                    return std::find(s.used.begin(), end, t.id) != end;
                });
                if (p.continuation_only || slot.count == slot.used.size() || spent)
                    continue;
            }
            auto link = std::make_shared<Link>(g, t, p, resume ? slot.parked.get() : nullptr);
            if (!link->session->client.Valid())
                continue;
            if (!resume)
                slot.used[slot.count++] = t.id;
            slot.parked.reset();
            std::atomic_store(&slot.published, std::move(link));
            slot.changed.store(true);
        }
    }

    Result Send(Endpoint peer, Bytes frame, auto&& send) {
        if (!Enabled())
            return Result::Direct;
        for (auto& slot : slots) {
            if (!slot.selected.load() || slot.endpoint.load() != Pack(peer))
                continue;
            // Pin the receive owner's snapshot. It first unpublishes the
            // route, then defers replacement until every sender has left.
            slot.senders.fetch_add(1);
            struct Pin {
                Slot& slot;
                ~Pin() { slot.senders.fetch_sub(1); }
            } pin{slot};
            if (!slot.selected.load())
                continue;
            auto* l = slot.rx.get();
            if (!l || slot.endpoint.load() != Pack(peer) || !slot.Current(*l) || !l->active.load())
                continue;
            bool attempted = false;
            const bool encoded = l->session->client.Send(frame, [&](Bytes wire) {
                attempted = true;
                return slot.Current(*l) && send(Server(), wire);
            });
            // A route can go down between selection and reserving a lane.
            if (!attempted && !l->session->client.Verified())
                return Result::Direct;
            return encoded ? Result::Sent : Result::Failed;
        }
        return Result::Direct;
    }

    // Poll and Receive are serialized on the existing socket owner.
    bool Due(std::int64_t now) const { return Enabled() && now >= last_poll + 50; }

    void Poll(std::int64_t now, std::int64_t wall, auto&& send) {
        if (!Enabled() || now < 0 || now > std::numeric_limits<std::int64_t>::max() - 600000 ||
            now < last_poll + 50)
            return;
        last_poll = now;
        if (const Seq next = located.load(); next && next != server.load()) {
            bool busy = false;
            for (auto& slot : slots) {
                const auto* l = slot.rx.get();
                busy |= slot.selected.load() || slot.senders.load() ||
                        (l && (l->started >= 0 || l->active.load() ||
                               l->session->client.Draining(now)));
            }
            if (!busy)
                server.store(next);
        }
        const Endpoint relay = Server();
        for (auto& slot : slots) {
            if (slot.changed.exchange(false)) {
                slot.selected.store(false);
                if (slot.senders.load()) {
                    slot.changed.store(true);
                    continue;
                }
                auto published = std::atomic_load(&slot.published);
                if (slot.rx == published) {
                    // A racing publication may have already been consumed.
                    slot.selected.store(slot.rx && slot.Current(*slot.rx) && slot.rx->active.load());
                } else {
                    slot.rx = std::move(published);
                    // Only the socket owner inspects a resumed client's state,
                    // after all old senders have left. A direct-only gap must
                    // not trigger an early relay request.
                    if (slot.rx && slot.rx->session->client.Requested()) {
                        slot.rx->attempted = true;
                        slot.rx->session->client.Pause();
                    }
                }
                slot.echo.store(false);
                slot.unanswered.store(false);
                slot.endpoint.store(slot.rx ? Pack(slot.rx->session->target) : 0);
            }
            if (!slot.rx || !slot.Current(*slot.rx))
                continue;
            auto& l = *slot.rx;
            if (wall >= invitations.expires) {
                slot.selected.store(false);
                l.retired.store(true);
                continue;
            }
            if (l.first < 0)
                l.first = now;
            // STUN may have learned a different port since the initial claim.
            // Never move an established connection to an advertised address.
            if (l.session->path == Path::Unknown) {
                const Seq preferred = l.preferred.load();
                if (preferred != Pack(l.session->target)) {
                    l.session->target = {std::uint32_t(preferred >> 16), std::uint16_t(preferred)};
                    l.check_until = 0;
                    slot.endpoint.store(preferred);
                }
            }
            // After negotiation begins, a native echo can come back via
            // the relay. Only our direct-only challenge proves both legs.
            if (!l.attempted && slot.echo.load() && slot.echo.exchange(false))
                l.DirectReply(now);
            if (now < l.healthy_until) {
                // A verified native echo every second avoids extra probes on
                // healthy links. Guest pairs without native echoes use checks.
                l.CheckDirect(now, send);
                continue;
            }
            // A playtest skips direct qualification, never direct delivery.
            // Send switches only after proof of an encrypted round trip.
            // Guests may have no native echoes. After exhausting the relay
            // budget, only a slow direct check can rearm the next outage.
            if (!prefer_relay && !l.active.load())
                l.CheckDirect(now, send);
            const bool qualify_direct = !l.healthy_until && l.session->path != Path::Relay;
            if ((!prefer_relay && qualify_direct && now - l.first < 3500) || l.abandoned)
                continue;
            // Never begin at an address a pending first lookup may replace.
            if (l.started < 0 && locating.load() && now - l.first < 3500)
                continue;
            if (l.started < 0) {
                l.attempted = true;
                l.started = now;
            }
            if (!l.active.load() && now - (l.lost < 0 ? l.started : l.lost) >= 30000) {
                l.session->client.Pause();
                l.started = -1;
                l.abandoned = true;
                if (l.lost < 0)
                    slot.unanswered.store(true);
                continue;
            }
            auto emit = [&](Bytes b) { send(relay, b); };
            if (!l.active.load() && now >= l.next_request) {
                if (invitations.Auto())
                    l.admission.Request(l.id, l.grant.side, device.pub, l.grant.id, wall, emit);
                else
                    l.Request(wall, emit);
                l.next_request = now + 1000;
            }
            l.session->client.Poll(now, emit);
            if (l.active.load() && !l.session->client.Verified()) {
                slot.selected.store(false);
                l.active.store(false);
                l.lost = now;
            }
        }
    }

    bool Receive(Endpoint source, Bytes packet, auto&& send, auto&& deliver) {
        const Endpoint relay = Server();
        if (!Enabled() || source != relay)
            return false;
        for (auto& slot : slots) {
            if (!slot.rx || !slot.Current(*slot.rx))
                continue;
            auto& l = *slot.rx;
            if (l.started < 0 && !l.session->client.Draining(last_poll))
                continue;
            if (packet.size() < 20 || std::memcmp(packet.data() + 4, l.id.data(), 16))
                continue;
            if (invitations.Auto() && !std::memcmp(packet.data(), "BBC2", 4)) {
                if (!l.active.load() && l.started >= 0)
                    l.admission.Answer(packet, l.grant.auth, [&](Bytes b) { send(relay, b); });
                break;
            }
            l.session->client.Receive(
                packet, [&](Bytes b) { send(relay, b); },
                [&](Bytes frame) {
                    if (slot.Current(l))
                        deliver(l.session->target, frame);
                }, last_poll);
            if (l.started >= 0 && l.session->client.Verified() && !l.active.load() && slot.Current(l)) {
                l.lost = -1;
                l.session->path = Path::Relay;
                l.active.store(true);
                slot.unanswered.store(false);
                slot.selected.store(true);
            }
            break;
        }
        return true;
    }
};
inline GameRoutes game_routes;

} // namespace Libraries::Net::UdpRelay
