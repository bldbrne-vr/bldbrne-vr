// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>

#include "core/vr/coop_pose.h"

namespace VR::Coop {

enum class NativePartyHp { None, One, Two, Unknown };

// The stock 1.09 SP_EFFECT_PARAM_ST maxHpRate is a float at +0x10.
// Don't divide out a guessed multiplier when a mod replaces the row.
constexpr NativePartyHp NativeEffect(std::int32_t id, float rate) {
    if (id == 7500)
        return rate == 1.5f ? NativePartyHp::One : NativePartyHp::Unknown;
    if (id == 7501)
        return rate == 2.0f ? NativePartyHp::Two : NativePartyHp::Unknown;
    return NativePartyHp::None;
}

// Only remove a specifically identified co-op effect. Other encounter,
// player-cycle and mod multipliers remain in the game's product.
constexpr float HpMultiplier(std::uint16_t bonus, NativePartyHp native) {
    if (native == NativePartyHp::Unknown)
        return 1.0f;
    const float factor = native == NativePartyHp::One ? 1.5f : native == NativePartyHp::Two ? 2.0f : 1.0f;
    return (1.0f + bonus / 100.0f) / factor;
}

// Sampled alongside the original product on the 2 Hz pose tick. The detour
// receives the game's freshly calculated product in xmm0. If it changed, use
// the active effect list again, never a rate inferred from the product alone.
struct HpRate {
    float product{};
    std::uint16_t bonus{}, boss_bonus{};
    NativePartyHp native{};
    bool normalize{};

    template <class Scan>
    float Multiplier(float live, bool part, Scan scan) const {
        if (!normalize)
            return HpMultiplier(bonus, NativePartyHp::None);
        if (part || !(live > 0.f) || !std::isfinite(live))
            return 1.f;
        const auto effect = live == product ? native : scan();
        return HpMultiplier(effect == NativePartyHp::None ? bonus : boss_bonus, effect);
    }
    constexpr std::uint64_t Pack() const {
        return (std::uint64_t{std::bit_cast<std::uint32_t>(product)} << 32) |
               (std::uint64_t{normalize} << 20) | (static_cast<std::uint64_t>(native) << 18) |
               (std::uint64_t{boss_bonus} << 9) | bonus;
    }
    static constexpr HpRate Unpack(std::uint64_t word) {
        return {std::bit_cast<float>(static_cast<std::uint32_t>(word >> 32)),
                static_cast<std::uint16_t>(word & 511), static_cast<std::uint16_t>((word >> 9) & 511),
                static_cast<NativePartyHp>((word >> 18) & 3), bool(word & (1u << 20))};
    }
};

// One pose writer, multiple damage/HP readers. Fill the inactive half, then
// publish once. Atomic fields plus a generation recheck cover a stalled reader
// that spans two swaps. No guest object is dereferenced through this table.
class HpRates {
public:
    static constexpr std::size_t Limit = 1024;
    void Begin() {
        for (auto& entry : banks[(writing + 1) & 1])
            entry.manager.store(0, std::memory_order_release);
        used = 0;
    }
    bool Insert(std::uint64_t manager, HpRate rate) {
        if (!manager || used == Limit || rate.bonus > MaxHpBonus || rate.boss_bonus > MaxHpBonus ||
            rate.native == NativePartyHp::Unknown || !(rate.product > 0.f) || !std::isfinite(rate.product))
            return false;
        auto& bank = banks[(writing + 1) & 1];
        auto i = Hash(manager);
        while (const auto key = bank[i].manager.load(std::memory_order_relaxed)) {
            if (key == manager)
                return false;
            i = (i + 1) & Mask;
        }
        bank[i].rate.store(rate.Pack(), std::memory_order_release);
        bank[i].manager.store(manager, std::memory_order_release);
        ++used;
        return true;
    }
    void Publish() {
        generation.store(++writing, std::memory_order_release);
    }
    std::optional<HpRate> Find(std::uint64_t manager) const {
        for (unsigned retry = 0; retry < 2; ++retry) {
            const auto before = generation.load(std::memory_order_acquire);
            const auto& bank = banks[before & 1];
            auto i = Hash(manager);
            std::optional<HpRate> found;
            for (std::size_t n = 0; n <= Limit; ++n, i = (i + 1) & Mask) {
                const auto key = bank[i].manager.load(std::memory_order_acquire);
                if (!key)
                    break;
                if (key == manager) {
                    found = HpRate::Unpack(bank[i].rate.load(std::memory_order_acquire));
                    break;
                }
            }
            if (before == generation.load(std::memory_order_acquire))
                return found;
        }
        return std::nullopt;
    }

private:
    static_assert(std::has_single_bit(Limit));
    static constexpr std::size_t Mask = 2 * Limit - 1;
    static constexpr std::size_t Hash(std::uint64_t manager) {
        return (manager * 0x9e3779b97f4a7c15ULL) >> (64 - std::bit_width(Mask));
    }
    struct Entry {
        std::atomic<std::uint64_t> manager{}, rate{};
    };
    std::array<std::array<Entry, Mask + 1>, 2> banks{};
    std::atomic<std::uint64_t> generation{};
    std::uint64_t writing{};
    std::size_t used{};
};

inline float IncomingDamage(float value, bool enemy, DifficultyPolicy policy) {
    if (!enemy || !policy.guests || !policy.damage || !std::isfinite(value) || value <= 0.f)
        return value;
    return std::min(2.0e9f, value * (1.f + policy.damage / 100.f));
}

struct EnemyHealth {
    std::int32_t hp{}, max{};
};

// A native co-op effect can disappear before the first restoration pass.
// Keep confirmed writes for the current world's bosses, using addresses only
// as identity tags. Never follow a saved pointer or infer a previous rate.
struct BossHpHistory {
    struct Actor {
        std::uint64_t manager{}, data{};
        std::uint32_t handle{};
        std::int32_t base{};
        bool operator==(const Actor&) const = default;
    };
    struct Record {
        Actor actor{};
        std::int32_t written{};
    };
    std::array<Record, 16> records{};
    std::size_t next{};
    std::uint64_t world{};

    void SetWorld(std::uint64_t id) {
        if (world != id) {
            records = {};
            world = id;
            next = 0;
        }
    }
    void Remember(Actor actor, std::int32_t maximum) {
        if (!world || !actor.handle || actor.handle == UINT32_MAX)
            return;
        for (auto& item : records) {
            if (item.actor == actor) {
                item.written = maximum;
                return;
            }
        }
        records[next] = {actor, maximum};
        next = (next + 1) % records.size();
    }
    bool Matches(Actor actor, std::int32_t maximum) const {
        return maximum > 0 && std::any_of(records.begin(), records.end(), [&](const auto& item) {
            return item.actor == actor && item.written == maximum;
        });
    }
};

// The game can land a hit between our read and write. Only replace the
// original adjacent hp/max pair, never resurrect or overwrite newer damage.
inline bool ReplaceHealth(void* address, EnemyHealth before, EnemyHealth after) {
    using Pair = std::atomic_ref<std::uint64_t>;
    if (!address || reinterpret_cast<std::uintptr_t>(address) % Pair::required_alignment)
        return false;
    auto expected = std::bit_cast<std::uint64_t>(before);
    return Pair(*static_cast<std::uint64_t*>(address)).compare_exchange_strong(
        expected, std::bit_cast<std::uint64_t>(after), std::memory_order_relaxed);
}

struct EnemyHpScaling {
    HpPolicy latest{}, previous{};

    // An enemy can sleep through the first scan after a join or departure.
    // Keep the two distinct active policies, including during restoration.
    void Remember(HpPolicy policy) {
        if (policy != latest && (policy.boss || policy.enemy)) {
            previous = latest;
            latest = policy;
        }
    }

    std::optional<EnemyHealth> Plan(std::int32_t base, float product, EnemyHealth live,
                                    bool boss, bool enabled,
                                    NativePartyHp native = NativePartyHp::None,
                                    bool confirmed_write = false) const {
        if (base <= 0 || live.hp <= 0 || live.max <= 0 || !(product > 0.0f) ||
            native == NativePartyHp::Unknown)
            return std::nullopt;
        // Match the game's float multiplication order and truncation, including
        // native effects. Never apply a percentage to an already boosted maximum.
        const auto maximum = [=](std::uint16_t bonus, bool normalize = false) {
            const float rate = HpMultiplier(bonus, normalize ? native : NativePartyHp::None);
            const float value = static_cast<float>(base) * (product * rate);
            if (!std::isfinite(value) ||
                value >= static_cast<float>(std::numeric_limits<std::int32_t>::max()))
                return 0;
            return std::max(1, static_cast<std::int32_t>(value));
        };
        const auto target = enabled ? maximum(boss ? latest.boss : latest.enemy, latest.normalize_native)
                                    : maximum(0);
        if (!target)
            return std::nullopt;
        if (target == live.max)
            return live;
        // The same character may gain or lose its boss bar between scans.
        const auto matches = [&](HpPolicy p) {
            return live.max == maximum(p.enemy, p.normalize_native) ||
                   live.max == maximum(p.boss, p.normalize_native);
        };
        if (!confirmed_write && live.max != maximum(0) && !matches(latest) && !matches(previous))
            return std::nullopt;
        const auto scaled = (std::int64_t{live.hp} * target + live.max / 2) / live.max;
        return EnemyHealth{static_cast<std::int32_t>(std::clamp<std::int64_t>(scaled, 1, target)),
                           target};
    }
};

} // namespace VR::Coop
