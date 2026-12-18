// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <string_view>

#include "udp_relay.h"

namespace Libraries::Net::UdpRelay {

inline bool Digest(const Key& key, Bytes bytes, Key& out) {
    unsigned int len = 0;
    return HMAC(EVP_sha256(), key.data(), int(key.size()), bytes.data(), bytes.size(), out.data(),
                &len) &&
           len == out.size();
}

// One ephemeral key per process. Only the public half is announced inside
// encrypted Friends messages. Key agreement runs on the discovery worker.
struct Automatic {
    Key secret{}, pub{}, auth{};
    Id fingerprint{};
    ~Automatic() {
        OPENSSL_cleanse(secret.data(), secret.size());
        OPENSSL_cleanse(auth.data(), auth.size());
    }

    static bool Identify(const Key& key, Id& id) {
        Key hash{};
        if (EVP_Digest(key.data(), key.size(), hash.data(), nullptr, EVP_sha256(), nullptr) != 1)
            return false;
        std::copy_n(hash.begin(), id.size(), id.begin());
        return id != Id{};
    }

    bool Agree(const Key& peer, std::string_view label, bool reverse, Key& out) const {
        using Pkey = std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)>;
        using Context = std::unique_ptr<EVP_PKEY_CTX, decltype(&EVP_PKEY_CTX_free)>;
        Pkey local(EVP_PKEY_new_raw_private_key(EVP_PKEY_X25519, nullptr, secret.data(), 32),
                   EVP_PKEY_free);
        Pkey remote(EVP_PKEY_new_raw_public_key(EVP_PKEY_X25519, nullptr, peer.data(), 32),
                    EVP_PKEY_free);
        if (!local || !remote || label.size() != 17)
            return false;
        Context ctx(EVP_PKEY_CTX_new(local.get(), nullptr), EVP_PKEY_CTX_free);
        std::array<Byte, 81> info{};
        std::memcpy(info.data(), label.data(), 17);
        std::memcpy(info.data() + 17, (reverse ? peer : pub).data(), 32);
        std::memcpy(info.data() + 49, (reverse ? pub : peer).data(), 32);
        Key shared{};
        size_t n = shared.size();
        const bool ok = ctx && EVP_PKEY_derive_init(ctx.get()) == 1 &&
                        EVP_PKEY_derive_set_peer(ctx.get(), remote.get()) == 1 &&
                        EVP_PKEY_derive(ctx.get(), shared.data(), &n) == 1 && n == shared.size() &&
                        shared != Key{} && Digest(shared, info, out);
        OPENSSL_cleanse(shared.data(), shared.size());
        return ok;
    }

    bool Start(const Key& server) {
        if (RAND_bytes(secret.data(), secret.size()) != 1)
            return false;
        std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> local(
            EVP_PKEY_new_raw_private_key(EVP_PKEY_X25519, nullptr, secret.data(), 32),
            EVP_PKEY_free);
        size_t n = pub.size();
        return local && EVP_PKEY_get_raw_public_key(local.get(), pub.data(), &n) == 1 &&
               n == pub.size() && Identify(pub, fingerprint) &&
               Agree(server, "BBVR-auto-auth-v1", false, auth);
    }
};

// Wire format shared with the relay service. One response per
// outstanding query and only for the original session, key, role and timestamp.
struct Admission {
    std::array<Byte, 109> query{};
    bool pending{};

    void Request(const Id& session, Byte side, const Key& pub, const Id& partner, std::int64_t wall,
                 auto& send) {
        std::memcpy(query.data(), "BBQ1", 4);
        std::memcpy(query.data() + 4, session.data(), 16);
        query[20] = side;
        std::memcpy(query.data() + 21, pub.data(), 32);
        std::memcpy(query.data() + 53, partner.data(), 16);
        for (size_t i = 0; i < 8; ++i)
            query[76 - i] = Byte(Seq(wall) >> (8 * i));
        pending = true;
        send(Bytes(query));
    }

    void Answer(Bytes packet, const Key& auth, auto&& send) {
        if (!pending || packet.size() != query.size() || std::memcmp(packet.data(), "BBC2", 4) ||
            std::memcmp(packet.data() + 4, query.data() + 4, 73))
            return;
        pending = false;
        auto proof = query;
        std::memcpy(proof.data(), "BBP1", 4);
        std::memcpy(proof.data() + 77, packet.data() + 77, 16);
        Key mac{};
        if (Digest(auth, Bytes(proof.data(), 93), mac)) {
            std::copy_n(mac.begin(), 16, proof.begin() + 93);
            send(Bytes(proof));
        }
    }
};
} // namespace Libraries::Net::UdpRelay
