// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <new>
#include <span>
#include <type_traits>

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>

namespace Libraries::Net::UdpRelay {

using Byte = std::uint8_t;
using Bytes = std::span<const Byte>;
using Key = std::array<Byte, 32>;
using Id = std::array<Byte, 16>;
using Seq = std::uint64_t;

// One controller-issued pair, one slot, one direction-specific nonce space.
// Poll and Receive share a single network owner. Send can run concurrently.
// Callbacks consume spans synchronously. Destruction requires all callers to stop.
// The caller filters by relay endpoint and keeps direct routing until Verified().
class Client final {
public:
    static constexpr size_t MaxWire = 1200;
    static constexpr size_t MaxFrame = 65507;
    static constexpr std::int64_t HealthMs = 2000, ReplyMs = 2000;

    enum class Handoff { FixedTicket, Coordinated };
    Client(const Id& id, Byte slot, const Key& auth, const Key& content,
           Handoff mode = Handoff::FixedTicket)
        : pair{id}, side{slot}, key{auth}, coordinated(mode == Handoff::Coordinated) {
        if (slot > 1 || id == Id{} || auth == Key{} || content == Key{} || auth == content ||
            !rx || RAND_bytes(ping.data(), ping.size()) != 1) {
            return;
        }
        // Keep a fingerprint for detecting accidental key reuse when adding
        // a second partner. Never keep a second plaintext copy of the key.
        if (EVP_Digest(auth.data(), auth.size(), auth_hash.data(), nullptr,
                       EVP_sha256(), nullptr) != 1 ||
            EVP_Digest(content.data(), content.size(), content_hash.data(), nullptr,
                       EVP_sha256(), nullptr) != 1) {
            return;
        }
        const auto* cipher = EVP_chacha20_poly1305();
        if (!cipher || EVP_DecryptInit_ex(rx.get(), cipher, nullptr, content.data(), nullptr) != 1) {
            return;
        }
        for (auto& lane : lanes) {
            if (!lane.tx || EVP_EncryptInit_ex(lane.tx.get(), cipher, nullptr, content.data(), nullptr) != 1) {
                return;
            }
        }
        valid = true;
    }
    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;
    ~Client() {
        OPENSSL_cleanse(key.data(), key.size());
    }

    bool Valid() const { return valid; }
    bool Verified() const { return verified; }
    bool Requested() const { return requested; } // Socket owner only.

    // Only the socket owner may pause a pending handoff. A partner may
    // already have received our ReadyPong. Drain those frames without
    // renewing that promise or allowing a late pong to select this path.
    void Pause() {
        suspended = true;
        verified = false;
        next_poll = 0;
    }

    bool Draining(std::int64_t at) const {
        return at < receive_until;
    }

    // Installation only. Each pair starts its own nonce counter at one.
    bool ConflictsWith(const Client& other) const {
        return pair == other.pair || auth_hash == other.auth_hash ||
               content_hash == other.content_hash || auth_hash == other.content_hash ||
               content_hash == other.auth_hash;
    }

    // Start only on a stalled summon. Keep polling on the network owner
    // while selected so the two endpoints can renew independently in place.
    void Poll(std::int64_t now_ms, auto&& send) {
        if (!valid || now_ms < next_poll ||
            now_ms > std::numeric_limits<std::int64_t>::max() - RenewalMs) {
            return;
        }
        now = now_ms;
        next_poll = now_ms + 250;
        if (suspended || (awaiting_echo && now >= echo_deadline && (coordinated || verified))) {
            // A long direct interval may have outlived the server binding.
            // Keep the sequence spaces, but require fresh proof on resumption.
            // Ready can belong to a binding that expires while the peer
            // is still joining. Retry even before the first verified pong,
            // but don't invalidate an outstanding registration on every ping.
            if (coordinated && (suspended || verified || !awaiting_ready)) {
                next_hello = 0;
                awaiting_ready = proving = false;
                ++exchange;
            }
            verified = false;
            suspended = receiving = awaiting_echo = false;
            next_probe = 0;
            if (!Draining(now))
                ClearParts();
        }
        if (now >= next_hello) {
            Id nonce;
            if (RAND_bytes(nonce.data(), nonce.size()) == 1) {
                requested = awaiting_ready = true;
                next_hello = now + (registered ? 2000 : 250);
                Control(Hello, nonce, send);
            }
        }
        if (!registered || now < next_probe) {
            return;
        }
        if (!awaiting_echo) {
            // A new challenge per health check. Late replies from an earlier
            // check must not keep an unresponsive route alive.
            if (RAND_bytes(ping.data(), ping.size()) != 1) {
                verified = false;
                return;
            }
            echo_deadline = now + (coordinated ? ReplyMs : 3000);
        }
        awaiting_echo = true;
        next_probe = now + (verified ? (coordinated ? 500 : 750) : 250);
        Probe(Ping, ping, send);
    }

    // Two immediately consecutive copies must fit the relay's 72 KiB
    // per-sender burst, including fragment metadata and IPv4/UDP headers.
    static constexpr bool FitsTwoCopies(size_t size) {
        constexpr size_t overhead = MaxWire - Piece + 28;
        return size <= Single || (size <= MaxFrame &&
            size + ((size + Piece - 1) / Piece) * overhead <= 36 * 1024);
    }

    bool Send(Bytes frame, auto&& send) {
        if (!verified || frame.size() < 4 || frame.size() > MaxFrame) {
            return false;
        }
        // The receive owner has lane 0 for probes. Never block a game thread
        // waiting for a cipher context, including during simultaneous sends.
        for (size_t i = 1; i < lanes.size(); ++i) {
            auto& lane = lanes[i];
            if (lane.busy.test_and_set(std::memory_order_acquire)) {
                continue;
            }
            struct Release {
                std::atomic_flag& flag;
                ~Release() { flag.clear(std::memory_order_release); }
            } release{lane.busy};
            if (frame.size() <= Single) {
                return Seal(lane.tx, Reserve(1), Whole, {}, frame, send);
            }
            // Reserve a contiguous range before sending any pieces. Concurrent
            // control messages or other frames must not split this range.
            const Seq base = Reserve((frame.size() + Piece - 1) / Piece);
            if (!base) {
                return false;
            }
            for (size_t offset = 0; offset < frame.size(); offset += Piece) {
                const std::array<Byte, 3> info{Byte(offset / Piece), Byte(frame.size() >> 8),
                                               Byte(frame.size())};
                const auto part = frame.subspan(offset, std::min(Piece, frame.size() - offset));
                if (!Seal(lane.tx, base + offset / Piece, Fragment, info, part, send)) {
                    return false;
                }
            }
            return true;
        }
        return false;
    }

    void Receive(Bytes packet, auto&& send, auto&& deliver, std::int64_t at = -1) {
        if (!requested || packet.size() < Header + Tag || packet.size() > MaxWire ||
            std::memcmp(packet.data(), "BBR2", 4) || std::memcmp(packet.data() + 4, pair.data(), 16)) {
            return;
        }
        const Bytes msg = packet.first(packet.size() - Tag);
        Id tag;
        if (!Mac(msg, tag) || CRYPTO_memcmp(tag.data(), packet.last(Tag).data(), Tag)) {
            return;
        }
        Seq seq = 0;
        for (Byte b : msg.subspan(22, 8)) {
            seq = (seq << 8) | b;
        }
        const Bytes body = msg.subspan(Header);
        if (!suspended && msg[20] == side && seq == exchange && body.size() == Tag && awaiting_ready) {
            if (msg[21] == Challenge) {
                std::memcpy(token.data(), body.data(), Tag);
                proving = true;
                Control(Proof, token, send);
            } else if (msg[21] == Ready && proving && !CRYPTO_memcmp(token.data(), body.data(), Tag)) {
                awaiting_ready = proving = false;
                // Retries share a number. A previous challenge/ready pair
                // cannot acknowledge the next renewal.
                ++exchange;
                next_hello = now + RenewalMs;
                if (!registered) {
                    registered = awaiting_echo = true;
                    echo_deadline = now + ReplyMs;
                    next_probe = now + 250;
                    Probe(Ping, ping, send);
                }
            }
            return;
        }
        if (!registered || msg[20] != (side ^ 1) || msg[21] != Data || !seq || body.size() <= Tag ||
            (seq <= highest && highest - seq >= 256)) {
            return;
        }
        const Seq block = seq >> 6, mask = Seq{1} << (seq & 63);
        auto& word = seen[block % seen.size()];
        if (word.block == block && (word.bits & mask))
            return;
        std::array<Byte, Plain + EVP_MAX_BLOCK_LENGTH> clear;
        if (!Open(msg.first(Header), body, clear.data())) {
            return;
        }
        if (word.block != block)
            word = {block, 0};
        word.bits |= mask;
        highest = std::max(highest, seq);
        const auto tick = at < 0 ? now : at;
        const bool accept_frame = (!suspended && receiving) || Draining(tick);
        const Bytes data(clear.data() + 1, body.size() - Tag - 1);
        if (!suspended && clear[0] == Ping && data.size() == Tag) {
            // A ready reply commits us to receive through a reply in flight,
            // the partner's next check and timeout, plus scheduling slack.
            // Local retries must neither erase nor renew that promise.
            if (coordinated && receiving) {
                constexpr auto grace = 2 * ReplyMs + HealthMs + 1000;
                receive_until = std::min(tick, std::numeric_limits<std::int64_t>::max() - grace) + grace;
            }
            Probe(coordinated && receiving ? ReadyPong : Pong, data, send);
        } else if (!suspended && (clear[0] == Pong || (coordinated && clear[0] == ReadyPong)) &&
                   awaiting_echo && data.size() == Tag && !CRYPTO_memcmp(ping.data(), data.data(), Tag)) {
            awaiting_echo = false;
            // An ordinary pong proves this endpoint can receive. Only a
            // ready pong proves the other endpoint can accept our game data.
            const bool first_proof = !receiving;
            if (first_proof && !Draining(tick))
                ClearParts();
            receiving = true;
            verified = !coordinated || clear[0] == ReadyPong;
            if (verified) {
                next_probe = now + (coordinated ? HealthMs : 5000);
            } else if (first_proof) {
                // Ask for readiness on the next socket tick. Further retries
                // remain rate limited even if the peer keeps replying.
                next_poll = next_probe = now;
            } else {
                next_probe = now + 250;
            }
        } else if (accept_frame && clear[0] == Whole && data.size() >= 4) {
            deliver(data);
        } else if (accept_frame && clear[0] == Fragment) {
            Assemble(seq, data, deliver);
        }
    }

private:
    static constexpr size_t Header = 30, Tag = 16;
    static constexpr size_t Plain = MaxWire - Header - 2 * Tag;
    static constexpr size_t Single = Plain - 1, Piece = Single - 3;
    static_assert((MaxFrame + Piece - 1) / Piece < 64);
    enum Wire : Byte { Hello = 1, Challenge, Proof, Ready, Data };
    enum Inner : Byte { Ping = 1, Pong, Whole, Fragment, ReadyPong };
    using Packet = std::array<Byte, MaxWire>;
    using Cipher = std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)>;

    bool Mac(Bytes data, Id& tag) const {
        std::array<Byte, EVP_MAX_MD_SIZE> digest;
        unsigned int size = 0;
        if (!HMAC(EVP_sha256(), key.data(), int(key.size()), data.data(), data.size(),
                  digest.data(), &size) || size < Tag) {
            return false;
        }
        std::memcpy(tag.data(), digest.data(), Tag);
        return true;
    }

    void Start(Packet& out, Wire kind, Seq seq) const {
        std::memcpy(out.data(), "BBR2", 4);
        std::memcpy(out.data() + 4, pair.data(), 16);
        out[20] = side;
        out[21] = kind;
        for (size_t i = 0; i < 8; ++i) {
            out[29 - i] = Byte(seq >> (8 * i));
        }
    }

    bool Finish(Packet& out, size_t len, auto& send) const {
        Id tag;
        if (!Mac(Bytes(out.data(), len), tag)) {
            return false;
        }
        std::memcpy(out.data() + len, tag.data(), Tag);
        const Bytes wire(out.data(), len + Tag);
        if constexpr (std::is_void_v<decltype(send(wire))>) {
            send(wire);
            return true;
        } else {
            return send(wire);
        }
    }

    void Control(Wire kind, const Id& value, auto& send) const {
        Packet packet;
        Start(packet, kind, exchange);
        std::memcpy(packet.data() + Header, value.data(), Tag);
        Finish(packet, Header + Tag, send);
    }

    void Probe(Inner kind, Bytes value, auto& send) {
        Seal(lanes[0].tx, Reserve(1), kind, {}, value, send);
    }

    static std::array<Byte, 12> Nonce(Bytes header) {
        std::array<Byte, 12> nonce{};
        nonce[3] = header[20];
        std::memcpy(nonce.data() + 4, header.data() + 22, 8);
        return nonce;
    }

    Seq Reserve(Seq count) {
        Seq first = counter.load(std::memory_order_relaxed);
        while (first <= std::numeric_limits<Seq>::max() - count) {
            if (counter.compare_exchange_weak(first, first + count, std::memory_order_relaxed)) {
                return first + 1;
            }
        }
        return 0; // Never wrap the nonce space.
    }

    bool Seal(Cipher& tx, Seq seq, Inner kind, Bytes info, Bytes data, auto& send) {
        if (!seq || 1 + info.size() + data.size() > Plain) {
            return false;
        }
        Packet out;
        Start(out, Data, seq);
        const auto nonce = Nonce(out);
        auto* body = out.data() + Header;
        body[0] = kind;
        std::copy(info.begin(), info.end(), body + 1);
        std::memcpy(body + 1 + info.size(), data.data(), data.size());
        const int len = int(1 + info.size() + data.size());
        int n = 0;
        if (EVP_EncryptInit_ex(tx.get(), nullptr, nullptr, nullptr, nonce.data()) != 1 ||
            EVP_EncryptUpdate(tx.get(), nullptr, &n, out.data(), Header) != 1 ||
            EVP_EncryptUpdate(tx.get(), body, &n, body, len) != 1 || n != len ||
            EVP_EncryptFinal_ex(tx.get(), body + len, &n) != 1 || n != 0 ||
            EVP_CIPHER_CTX_ctrl(tx.get(), EVP_CTRL_AEAD_GET_TAG, Tag, body + len) != 1) {
            return false;
        }
        return Finish(out, Header + len + Tag, send);
    }

    bool Open(Bytes header, Bytes body, Byte* clear) {
        const auto nonce = Nonce(header);
        Id tag;
        std::memcpy(tag.data(), body.last(Tag).data(), Tag);
        const int len = int(body.size() - Tag);
        int n = 0;
        return EVP_DecryptInit_ex(rx.get(), nullptr, nullptr, nullptr, nonce.data()) == 1 &&
               EVP_CIPHER_CTX_ctrl(rx.get(), EVP_CTRL_AEAD_SET_TAG, Tag, tag.data()) == 1 &&
               EVP_DecryptUpdate(rx.get(), nullptr, &n, header.data(), Header) == 1 &&
               EVP_DecryptUpdate(rx.get(), clear, &n, body.data(), len) == 1 && n == len &&
               EVP_DecryptFinal_ex(rx.get(), clear + len, &n) == 1 && n == 0;
    }

    struct Partial {
        Seq base{}, bits{};
        size_t size{};
        std::array<Byte, MaxFrame> bytes;
    };

    void ClearParts() {
        for (auto& part : parts) {
            if (part)
                part->base = 0;
        }
    }

    void Assemble(Seq seq, Bytes data, auto& deliver) {
        if (data.size() <= 3) {
            return;
        }
        const size_t index = data[0], total = size_t(data[1]) * 256 + data[2];
        const size_t offset = index * Piece;
        if (total <= Single || total > MaxFrame || offset >= total || seq <= index ||
            data.size() - 3 != std::min(Piece, total - offset)) {
            return;
        }
        const Seq base = seq - index;
        // One partial per concurrent send lane, allocated only on a large receive.
        auto* slot = &parts[0];
        for (auto& p : parts) {
            if (p && p->base == base) {
                slot = &p;
                break;
            }
            if (!p || (*slot && p->base < (*slot)->base)) {
                slot = &p;
            }
        }
        if (!*slot) {
            slot->reset(new (std::nothrow) Partial);
            if (!*slot) {
                return;
            }
        }
        auto& p = **slot;
        if (p.base != base) {
            if (p.base > base) {
                return;
            }
            p.base = base;
            p.bits = 0;
            p.size = total;
        }
        if (p.size != total) {
            return;
        }
        std::memcpy(p.bytes.data() + offset, data.data() + 3, data.size() - 3);
        p.bits |= Seq{1} << index;
        if (p.bits == (Seq{1} << ((total + Piece - 1) / Piece)) - 1) {
            p.base = 0;
            deliver(Bytes(p.bytes.data(), total));
        }
    }

    Id pair;
    Byte side;
    Key key, auth_hash{}, content_hash{};
    const bool coordinated;
    struct Lane {
        Cipher tx{EVP_CIPHER_CTX_new(), EVP_CIPHER_CTX_free};
        std::atomic_flag busy{};
    };
    static constexpr size_t SendLanes = 4;
    static_assert(SendLanes * ((MaxFrame + Piece - 1) / Piece) <= 256);
    std::array<Lane, 1 + SendLanes> lanes;
    Cipher rx{EVP_CIPHER_CTX_new(), EVP_CIPHER_CTX_free};
    Id token{}, ping{};
    bool valid{}, requested{}, proving{}, registered{};
    bool receiving{}, suspended{};
    std::atomic<bool> verified{false};
    static constexpr std::int64_t RenewalMs = 10 * 60 * 1000;
    bool awaiting_ready{}, awaiting_echo{};
    std::int64_t now{}, next_poll{}, next_hello{}, next_probe{}, echo_deadline{};
    std::atomic<Seq> counter{0};
    std::int64_t receive_until{};
    Seq exchange{}, highest{};
    // Four reservations of up to 58 fragments fit in 256 packets, which
    // can straddle five aligned words. Update only after authentication.
    struct Word { Seq block{}, bits{}; };
    std::array<Word, 5> seen{};
    std::array<std::unique_ptr<Partial>, SendLanes> parts;
};

} // namespace Libraries::Net::UdpRelay
