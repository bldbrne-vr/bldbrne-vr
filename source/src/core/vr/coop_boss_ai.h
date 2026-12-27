// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <span>
#include "common/types.h"
#include "core/vr/boss_target.h"
#include "core/vr/coop_difficulty.h"

namespace VR::Coop::BossAI {
namespace Scope {
constexpr size_t Header = 64, Entry = 24, Row = 388, Type = 302;
template <class T>
T At(std::span<const u8> data, size_t off) {
    T value{};
    if (off <= data.size() && sizeof(T) <= data.size() - off)
        std::memcpy(&value, data.data() + off, sizeof(T));
    return value;
}
template <class F>
bool WithTable(u64 repo, F read, auto visit) {
    auto field = [&](u64 base, u64 off) -> u64 {
        if (base < 65536 || base % 8 || base > UINT64_MAX - off)
            return 0;
        return At<u64>(read(base + off, 8), 0);
    };
    auto resource = field(repo, 0x228);
    if (!resource || !At<u32>(read(repo + 0x220, 4), 0))
        return false;
    auto table = field(field(resource, 0x70), 0x70);
    if (table < 65536 || table % 4)
        return false;
    auto h = read(table, Header);
    size_t n = At<uint16_t>(h, 10);
    size_t start = Header + n * Entry, size = start + n * Row;
    if (h.size() != Header || !n || n > 8192 || At<uint16_t>(h, 8) != 5 ||
        std::memcmp(h.data() + 12, "NPC_PARAM_ST", 13) || At<u64>(h, 48) != start ||
        At<u32>(h, 0) != size)
        return false;
    auto bytes = read(table, size);
    if (bytes.size() != size)
        return false;
    visit(bytes, n);
    return true;
}
// Search for the exact row. Check the long offset before reading either byte.
inline int TypeOf(std::span<const u8> bytes, size_t n, u32 npc) {
    if (!npc || n > 8192 || bytes.size() < Header + n * (Entry + Row))
        return -1;
    size_t lo = 0, hi = n;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2, at = Header + mid * Entry;
        const auto id = At<u32>(bytes, at);
        if (id < npc)
            lo = mid + 1;
        else if (id > npc)
            hi = mid;
        else {
            size_t pos = Header + n * Entry + mid * Row;
            if (At<u64>(bytes, at + 8) != pos)
                return -1;
            return bytes[pos + Type];
        }
    }
    return -1;
}
// Require a real, current boss bar even for npcType 1. Some rows are friendly summons.
// A few campaign bar owners (Micolash, Wet Nurse, Failures, Emissary) have type 0.
constexpr bool Eligible(u32 npc, int type) {
    if (type == 1)
        return true;
    return type == 0 &&
           (npc == 6380 || npc == 551000 || npc == 403050 || npc == 250080 || npc == 257010);
}
using BossTarget::Owner;
constexpr bool Valid(u32 h) {
    return h && h != ~0u;
}
constexpr u32 Key(u32 npc, unsigned bar) {
    return npc && npc < (1u << 30) && bar < 3 ? npc | (bar << 30) : 0;
}
struct Actor {
    u32 id{}, npc{};
    u8* chr{};
};
struct Group {
    Actor bar{}, members[4]{};
    unsigned count{};
    void Link(Actor a) {
        if (!Valid(a.id) || a.id == bar.id || !bar.npc || Owner(a.npc) != bar.npc)
            return;
        for (unsigned i = 0; i < count; ++i)
            if (members[i].id == a.id)
                return;
        if (count < 4)
            members[count++] = a;
    }
};
} // namespace Scope

// Up to three hunters' ids, written by the game thread and read as one by its AI threads. The used
// ones come first.
class HunterIds {
public:
    using Ids = std::array<u32, MaxGuests>;
    // One writer.
    void Store(const Ids& next) {
        const u32 v = version.load(std::memory_order_relaxed);
        version.store(v + 1, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_release);
        for (size_t i = 0; i < next.size(); ++i)
            ids[i].store(next[i], std::memory_order_relaxed);
        version.store(v + 2, std::memory_order_release);
    }
    // False while they change: the caller leaves the game's own choice.
    bool Load(Ids& out, u32& seen) const {
        seen = version.load(std::memory_order_acquire);
        if (seen & 1)
            return false;
        for (size_t i = 0; i < out.size(); ++i)
            out[i] = ids[i].load(std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_acquire);
        return version.load(std::memory_order_relaxed) == seen;
    }
    bool Unchanged(u32 seen) const {
        return version.load(std::memory_order_acquire) == seen;
    }
    bool Any() const {
        return ids[0].load(std::memory_order_relaxed) != 0;
    }
    static bool Has(const Ids& list, u32 id) {
        return id && std::find(list.begin(), list.end(), id) != list.end();
    }

private:
    std::atomic<u32> version{};
    std::array<std::atomic<u32>, MaxGuests> ids{};
};

// Host-side, the whole party, a bounded four-bucket history. No player pointers are retained.
struct Pressure {
    struct Entry {
        u32 id{}, hits[4]{};
        u32 Sum() const {
            return hits[0] + hits[1] + hits[2] + hits[3];
        }
    } hunters[MaxGuests + 1]{};
    s64 stamp{}, next{}, end{};
    u32 chosen{};
    bool committed{};
    // Once the boss commits, hand selection back on the next action boundary.
    bool NewAction(bool moving) {
        if (!chosen)
            return false;
        if (committed) {
            chosen = 0;
            committed = false;
            return true;
        }
        committed = !moving;
        return false;
    }
    void Age(s64 now) {
        const s64 sec = now / 1'000'000'000LL;
        if (sec == stamp)
            return;
        for (auto& row : hunters) {
            for (int j = 1; j <= 4 && j <= sec - stamp; ++j)
                row.hits[(stamp + j) & 3] = 0;
            if (!row.Sum())
                row = {};
        }
        stamp = sec;
    }
    void Hit(u32 id, u32 delta, s64 now) {
        if (!id || !delta)
            return;
        Age(now);
        Entry* empty = nullptr;
        for (auto& row : hunters) {
            if (row.id == id) {
                row.hits[stamp & 3] += delta;
                return;
            }
            if (!row.id)
                empty = &row;
        }
        if (empty) {
            empty->id = id;
            empty->hits[stamp & 3] = delta;
        }
    }
    u32 Pick(const u32* nearby, int n, s64 now, bool moving, const Tempo::Preset& cfg) {
        Age(now);
        u32 top = 0, first = 0, second = 0;
        bool present = false;
        for (int i = 0; i < n; ++i) {
            if (chosen == nearby[i])
                present = true;
            for (auto& row : hunters)
                if (row.id == nearby[i]) {
                    auto v = row.Sum();
                    if (v > first) {
                        second = first;
                        first = v;
                        top = row.id;
                    } else if (v > second)
                        second = v;
                }
        }
        if (n < 2 || !present || now >= end) {
            chosen = 0;
            committed = false;
        }

        if (cfg.focus_ms && !chosen && n >= 2 && moving && now >= next && first >= 150 &&
            first >= second + second / 4 + 40) {
            chosen = top;
            end = now + cfg.focus_ms * 1000000LL;
            next = now + cfg.rest_ms * 1000000LL;
        }
        return chosen;
    }
};
// One host ticket per bar. Nonzero stream identifies the guest's cumulative counter.
// Changing a network route alone must not count that counter twice.
struct Wire {
    u64 room, round;
    u32 magic, npc, total, stream;
};
static_assert(sizeof(Wire) == 32);
constexpr u32 Magic = 0x31494142; // BAI1
struct Credit {
    s64 since{};
    u32 hunter{}, total{}, stream{};
    u32 Accept(u32 id, s64 route, const Wire& w) {
        if (!id || !w.stream || !w.total || w.total > 1000000)
            return 0;
        if (hunter != id)
            *this = {route, id, 0, w.stream};
        if (route < since)
            return 0;
        if (stream != w.stream) {
            // A replacement route may still deliver the old stream. Compare wrapping serials.
            if (s32(w.stream - stream) <= 0)
                return 0;
            total = 0;
            stream = w.stream;
        }
        since = route;
        if (w.total <= total)
            return 0;
        const auto delta = w.total - total;
        total = w.total;
        return delta;
    }
};
struct Trial {
    u64 room{}, round{};
    u32 npc{}, boss{}, sent{}, stream{}, baseline{};
    s64 start{}, refresh{}, echo{};
    Credit credits[MaxGuests]{};
};
} // namespace VR::Coop::BossAI
