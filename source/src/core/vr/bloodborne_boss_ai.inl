// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
// Included inside bloodborne_seamless.cpp to share the game thread's authoritative room,
// player and downed state. Only the host steers AI. Guests report their own confirmed damage.
namespace BossCombat {
using namespace VR::Coop::BossAI;
std::atomic<u32> handle{}, hostHandle{};
bool installed{}, host{};
namespace Observe {
namespace Tempo = VR::Coop::Tempo;
// The game thread publishes one coherent snapshot for native goal/selection calls.
// Inactive outside an agreed co-op fight. No polling settings from AI callbacks.
unsigned preset{}, seats{};
std::atomic<unsigned> tempo{};
void SetTempo(unsigned up) {
    const unsigned value = up >= 2 && up <= VR::Coop::MaxGuests + 1 && preset ? (std::min(up, seats) << 8) | preset : 0;
    if (tempo.load(std::memory_order_relaxed) != value) {
        tempo.store(value, std::memory_order_release);
        LOG_INFO(Core, "VR coop: the boss's pace: {}",
                 value ? fmt::format("for {} hunters up", value >> 8) : "the game's own");
    }
}
std::atomic<u64> gate{};
HunterIds fallen{};
std::atomic<bool> newObserver{};
std::atomic<u32> localId{};
u8* Target(u8* e) {
    if (!Plausible(e))
        return nullptr;
    const u32 kind = Read<u32>(e + 0x28);
    return kind == 1 ? e + 0x48 : kind == 2 ? e + 0x60 : nullptr;
}

u32 IdOf(u8* t) {
    if (!Plausible(t))
        return 0;
    u8* vt = Read<u8*>(t);
    if (vt < g_base || vt > g_base + 0x5500000 - 0xb0)
        return 0;
    auto* fn = Read<u8*>(vt + 0xa8);
    if (fn < g_base || fn >= g_base + 0x4000000)
        return 0;
    return reinterpret_cast<u32(PS4_SYSV_ABI*)(u8*)>(fn)(t);
}
struct Binding {
    std::atomic<u64> token{}, observer{};
    std::mutex change;

    void Bind(u64 value) {
        if (token.load() == value)
            return;
        std::lock_guard lock(change);
        token.store(0);
        observer.store(0);
        token.store(value);
    }
};
// One lane per native health bar. Only atomic fields and Binding cross threads.
struct Lane {
    Binding actors[5]{};
    u64 address{};

    std::atomic<u32> prefer{};
    std::atomic<s64> until{};
    // Change the counter generation atomically so a late damage callback cannot pay a new boss.
    std::atomic<u64> damage{};
    u32 Paid() const {
        return u32(damage.load(std::memory_order_relaxed));
    }
    void CreditHit(u64 seen, u32 delta) {
        if (!delta)
            return;
        while (u32(seen) + u64(delta) <= 1000000) {
            const u64 epoch = seen >> 32;
            if (damage.compare_exchange_weak(seen, seen + delta, std::memory_order_relaxed))
                return;
            if ((seen >> 32) != epoch)
                return;
        }
    }
    HunterIds others{};

    int movementAnim = -1, prev = -1;
    u64 ring{};
    Pressure pressure{};
    Trial trial{};
    u64 lastRound{}, lastRoom{};
    void Reset() {
        for (auto& a : actors)
            a.Bind(0);
        pressure = {};
        prefer.store(0);
        others.Store({});
        movementAnim = -1;
        until.store(0);
        damage.store((damage.load() & 0xffffffff00000000ull) + (1ull << 32));
        trial = {};
        address = 0;
        prev = -1;
        ring = 0;
    }
    void Release() {
        pressure.chosen = 0;
        pressure.committed = false;
        prefer.store(0, std::memory_order_release);
        until.store(0);
        others.Store({});
    }
    void Publish(u32 id, u32 act, s64 now, u8* ply, const Transform* center);
    void Animation(int id);
    template <class ReadRange>
    void Action(ReadRange read) {
        auto invalid = [&]() {
            ring = 0;
            Animation(-1);
        };
        const auto chr = read(address, 0x3b8);
        if (!trial.boss || Scope::At<u32>(chr, 8) != trial.boss ||
            Scope::At<u32>(chr, 0x70) != (trial.npc & 0x3fffffffu)) {
            invalid();
            return;
        }
        auto mods = Scope::At<u64>(chr, 0x3b0);
        auto ta = Scope::At<u64>(read(mods, 0x20), 0x18);
        auto clip = read(ta, 0xc4);
        if (clip.size() != 0xc4 || Scope::At<u8*>(clip, 0) != g_base + 0x5335190) {
            invalid();
            return;
        }
        int w = Scope::At<int>(clip, 0xc0);
        if (w < 0 || w >= 10) {
            invalid();
            return;
        }
        if (ring != ta) {
            ring = ta;
            prev = w;
            Animation(-1);
        }
        while (prev != w) {
            int id = Scope::At<int>(clip, 0x20 + prev * 16);
            prev = (prev + 1) % 10;
            Animation(id);
        }
    }
};
Lane lanes[3];
u64 Token(u32 h, u32 npc) {
    return (u64(npc) << 32) | h;
}
void Refresh() {
    u64 enabled = 0;
    for (auto& l : lanes) {
        if (!l.trial.boss || (!fallen.Any() && !l.prefer.load()))
            continue;
        for (auto& a : l.actors)
            if (auto p = a.observer.load()) {
                enabled = enabled && enabled != p ? ~0ull : p;
            }
    }
    gate.store(enabled, std::memory_order_release);
}
bool Register(u32 h, u32 npc, u64 addr) {
    if (!Scope::Valid(h) || !npc || !addr)
        return false;
    const u64 token = Token(h, npc);
    for (auto& l : lanes)
        for (auto& a : l.actors) {
            if (a.token.load() != token)
                continue;
            if (a.observer.load() != addr) {
                std::unique_lock lock(a.change, std::try_to_lock);
                if (!lock || a.token.load() != token)
                    return false;
                if (a.observer.load() != addr) {
                    a.observer.store(addr);
                    newObserver.store(true, std::memory_order_release);
                }
            }
            return true;
        }
    return false;
}
// Game thread only. Refresh confirmed identities at the existing world sample,
// then share one live roster across all bars until the next game update.
struct Roster {
    std::array<u32, VR::Coop::MaxGuests> guests{};
    u32 alive[VR::Coop::MaxGuests + 1]{};
    int up{};
    void Confirm(s64 now) {
        guests = {};
        const auto routes = CoopHunterRoutes(now);
        unsigned n = 0;
        for (const auto& entry : routes.entries) {
            if (!Scope::Valid(entry.hunter) || !entry.route.endpoint)
                continue;
            bool unique = true;
            for (const auto& other : routes.entries)
                if (&other != &entry &&
                    (other.hunter == entry.hunter || other.route.endpoint == entry.route.endpoint))
                    unique = false;
            if (!unique)
                continue;
            if (n >= guests.size() || n + 1 >= seats) {
                guests = {};
                return;
            }
            guests[n++] = entry.hunter;
        }
    }
    bool Alive(u32 h) const {
        return std::find(alive, alive + up, h) != alive + up;
    }
};
Roster roster{};
void Reset() {
    roster = {};
    SetTempo(0);
    handle.store(0);
    gate.store(0);
    fallen.Store({});
    localId.store(0);
    hostHandle.store(0);
    for (auto& l : lanes)
        l.Reset();
}
bool Moving(int a) {
    return a == 0 || (a >= 200 && a <= 203) || a == 500 || (a >= 600 && a <= 604);
}
void Lane::Animation(int id) {
    if (id == movementAnim)
        return;
    movementAnim = id;
    if (!pressure.NewAction(Moving(id)))
        return;
    Release();
    Refresh();
}
bool CloseScore(float v, float top) {
    const auto rules = tempo.load(std::memory_order_acquire);
    if (!rules)
        return false;
    return std::isfinite(v) && std::isfinite(top) && top > 0 &&
           v >= top * Tempo::presets[rules & 3].score;
}
u8* PS4_SYSV_ABI Select(u8* head, u8* best) {
    auto* picked = Target(best);
    const u64 addr = reinterpret_cast<u64>(head);
    const u64 active = gate.load(std::memory_order_acquire);
    if (!picked || !addr || (active != addr && active != ~0ull))
        return picked;
    Lane* owner = nullptr;
    for (auto& l : lanes)
        for (auto& a : l.actors)
            if (a.observer.load() == addr && a.token.load()) {
                if (owner)
                    return picked;
                owner = &l;
            }
    if (!owner)
        return picked;
    auto& prefer = owner->prefer;
    auto& others = owner->others;
    HunterIds::Ids lost{}, rest{};
    u32 lost_seen{}, rest_seen{};
    const u32 want = prefer.load(std::memory_order_acquire);
    if (!fallen.Load(lost, lost_seen) || !others.Load(rest, rest_seen) || (!lost[0] && !want))
        return picked;
    auto down = [&lost](u32 id) { return HunterIds::Has(lost, id); };
    const u32 old = IdOf(picked);
    const bool skip = down(old);
    // Never override a scripted target, NPC, or the game's own choice of the leader.
    if (!skip && (!want || old == want || !old || down(want) ||
                  !HunterIds::Has(rest, old) ||
                  NowNs() >= owner->until.load(std::memory_order_relaxed)))
        return picked;
    float score = Read<float>(g_base + 0x4925850);
    const float native = skip ? 0 : Read<float>(best + 0x30);
    auto* node = Read<u8*>(head);
    u8* alt = nullptr;
    float candidate = 0;
    for (int i = 0; Plausible(node) && i < 32; ++i, node = Read<u8*>(node + 8)) {
        if (node == best || (node[2] & 127) != 1)
            continue;
        float v = Read<float>(node + 0x30);
        if (!(v > score))
            continue;
        u8* t = Target(node);
        const auto id = IdOf(t);
        if (!id || id == ~0u || down(id))
            continue;
        if (skip) {
            score = v;
            alt = t;
        } else if (id == want) {
            candidate = v;
            alt = t;
            break;
        }
    }
    if (!skip) {
        const bool eligible = alt && CloseScore(candidate, native);
        return eligible && owner->prefer.load() == want && fallen.Unchanged(lost_seen) ? alt : picked;
    }
    return fallen.Unchanged(lost_seen) && gate.load() == active ? alt : picked;
}

using SetFn = void(PS4_SYSV_ABI*)(u8*, s32, int, int, float, float);
void PS4_SYSV_ABI Apply(u8* hp, s32 value, int a, int b, float x, float y, u8* actor) {
    Lane* match = nullptr;
    u64 seen = 0;
    const u32 me = localId.load(std::memory_order_relaxed);
    if (me && Plausible(hp) && Plausible(actor) && Read<u32>(actor + 8) == me) {
        auto* target = Read<u8*>(hp);
        if (Plausible(target)) {
            const auto token = Token(Read<u32>(target + 8), Read<u32>(target + 0x70));
            if (token)
                for (auto& l : lanes) {
                    seen = l.damage.load(std::memory_order_relaxed);
                    if (l.actors[0].token.load() == token) {
                        match = &l;
                        break;
                    }
                }
        }
    }
    const s32 before = match ? Read<s32>(hp + 8) : 0;
    reinterpret_cast<SetFn>(g_base + 0x1a0d470)(hp, value, a, b, x, y);
    if (!match)
        return;
    const s32 after = Read<s32>(hp + 8);
    if (before > after && after >= 0 && before <= 1000000)
        match->CreditHit(seen, u32(before - after));
}
struct In {
    Wire w;
    u64 ep;
    s64 ns;
};
std::mutex mu;
std::array<In, 16> box{};
unsigned nMsg = 0;
std::atomic<bool> ready{};
bool Packet(u64 ep, const u8* data, size_t len) {
    if (len != sizeof(Wire) || !data)
        return false;
    Wire w;
    std::memcpy(&w, data, sizeof(w));
    if (w.magic != Magic)
        return false;
    if (!handle.load(std::memory_order_acquire) || (w.stream != 0) != (hostHandle.load() != 0))
        return true;
    if (!w.round || !ep || w.room != g_room_id.load() || !w.room || w.total > 1000000 ||
        (w.npc >> 30) >= 3 || (!w.stream && w.total) || (w.stream && !w.total))
        return true;
    std::lock_guard lock(mu);
    if (nMsg < box.size()) {
        box[nMsg++] = {w, ep, NowNs()};
        ready.store(true, std::memory_order_release);
    }
    return true;
}
// Game update only. Re-use the health check across all three bars. No transforms here.
void UpdateLife(s64 now) {
    if (!host)
        return;
    auto& up = roster.up;
    up = 0;
    static HunterIds::Ids told{}; // what `fallen` holds
    HunterIds::Ids down{};
    unsigned count = 0;
    auto* const main = MainPlayer();
    ForEachPlayer([&](u8* ch) {
        const int type = Read<s32>(ch + 0x78);
        if (type != 0 && type != 1)
            return;
        const u32 id = Read<u32>(ch + 8);
        if (!Scope::Valid(id) || roster.Alive(id) || HunterIds::Has(down, id))
            return;
        const int hp = ChrHp(ch);
        if (hp < 0)
            return;
        const bool local = ch == main;
        if (!local && !HunterIds::Has(roster.guests, id)) {
            // A fallen partner can stop sending poses. Keep excluding a confirmed body,
            // but never count a summoned NPC or a stale player slot as a living hunter.
            if (hp || std::none_of(g_downed.begin(), g_downed.end(), [ch](const auto& ptr) {
                    return ptr.load(std::memory_order_relaxed) == ch;
                }))
                return;
        }
        const auto control = Read<u8*>(ch + 0x58);
        if (hp == 0 || (local && g_death.kept) ||
            (Plausible(control) && (Read<std::uint16_t>(control + 0x114) & 1))) {
            if (count < down.size())
                down[count++] = id;
        } else if (Plausible(control) && up < static_cast<int>(std::size(roster.alive)))
            roster.alive[up++] = id;
    });
    SetTempo(up);
    if (!up)
        down = {};
    const bool changed = told != down || fallen.Any() != (down[0] != 0);
    if (changed) {
        told = down;
        fallen.Store(down);
    }
    bool refresh = newObserver.load(std::memory_order_acquire) && newObserver.exchange(false);
    refresh |= changed;
    for (auto& l : lanes) {
        const auto lead = l.pressure.chosen;
        if (!l.trial.boss || !lead)
            continue;
        if (now >= l.pressure.end || up < 2 || !roster.Alive(lead)) {
            l.Release();
            refresh = true;
        }
    }
    if (refresh)
        Refresh();
}
void Lane::Publish(u32 id, u32 act, s64 now, u8* ply, const Transform* center) {
    u64 room = g_room_id.load();
    if (!id || !room || !Plausible(ply)) {
        if (trial.boss)
            Reset();
        return;
    }
    if (trial.boss != id || trial.npc != act || trial.room != room) {
        Reset();
        trial.boss = id;
        trial.npc = act;
        trial.room = room;
        trial.start = now;
        if (room != lastRoom) {
            lastRoom = room;
            lastRound = 0;
        }
        if (host)
            trial.round = now;
        else {
            // Monotone across local bar resets, including two resets in one millisecond.
            static u32 serial{};
            u32 candidate = u32(now / 1000000);
            if (!candidate || (serial && s32(candidate - serial) <= 0))
                candidate = serial + 1;
            serial = trial.stream = candidate ? candidate : 1;
        }
        localId.store(Read<u32>(ply + 8));
    }
    if (!host)
        return;
    u32 nearby[VR::Coop::MaxGuests + 1]{};
    int n = 0;
    if (center)
        ForEachPlayer([&](u8* ch) {
            const int type = Read<s32>(ch + 0x78);
            if ((type != 0 && type != 1) || n >= static_cast<int>(std::size(nearby)))
                return;
            const auto id = Read<u32>(ch + 8);
            if (!roster.Alive(id) || std::find(nearby, nearby + n, id) != nearby + n)
                return;
            Transform p{};
            if (!ReadTransform(ch, p))
                return;
            float d = 0;
            for (int j = 0; j < 3; ++j) {
                auto x = p.pos[j] - center->pos[j];
                d += x * x;
            }
            if (d <= 144.f && std::abs(p.pos[1] - center->pos[1]) < 3.5f)
                nearby[n++] = id;
        });
    const auto lead = pressure.Pick(nearby, n, now, Moving(movementAnim), Tempo::presets[preset]);
    HunterIds::Ids rest{};
    if (lead)
        for (int j = 0, k = 0; j < n; ++j)
            if (nearby[j] != lead && k < static_cast<int>(rest.size()))
                rest[k++] = nearby[j];
    others.Store(rest);
    until.store(lead ? pressure.end : 0, std::memory_order_relaxed);
    prefer.store(lead, std::memory_order_release);
}
// The receive thread only queues bounded reports. Resolve routes and apply cumulative
// totals on the game thread. Tickets repeat every two seconds, hits get one delayed echo.
void Dispatch(s64 now) {
    if (ready.load(std::memory_order_acquire)) {
        std::array<In, 16> batch;
        unsigned num = 0;
        {
            std::lock_guard lock(mu);
            num = nMsg;
            std::copy_n(box.begin(), num, batch.begin());
            nMsg = 0;
            ready.store(false);
        }
        auto routes = host ? CoopHunterRoutes(now) : Coop::HunterRoutes{};
        for (unsigned i = 0; i < num; ++i) {
            const auto& e = batch[i];
            const auto& w = e.w;
            if ((w.npc >> 30) >= 3)
                continue;
            auto& lane = lanes[w.npc >> 30];
            auto& t = lane.trial;
            auto& lastRound = lane.lastRound;
            auto& pressure = lane.pressure;
            if (!t.boss || e.ns < t.start || now - e.ns > Second || w.room != t.room ||
                w.npc != t.npc)
                continue;
            if (!host) {
                // A guest can rediscover the same bar while its host keeps the ticket.
                // A new host ticket can also arrive while the guest still holds the old one.
                if (!w.stream && e.ep == g_host_ep.load() && w.round >= lastRound &&
                    w.round != t.round) {
                    if (t.round) {
                        // No credit for a previous round's hits. Keep unsent new damage.
                        t.baseline = t.sent;
                        t.echo = 0;
                    }
                    lastRound = t.round = w.round;
                }
                continue;
            }
            if (!w.stream || w.round != t.round || !w.total)
                continue;
            u32 hunter = 0;
            s64 since = 0;
            for (auto r : routes.entries)
                if (r.route.endpoint == e.ep && r.route.since <= e.ns) {
                    if (hunter) {
                        hunter = 0;
                        break;
                    }
                    hunter = r.hunter;
                    since = r.route.since;
                }
            if (!hunter)
                continue;
            // Bind to a uniquely confirmed hunter. A stale route cannot occupy a seat forever.
            Credit* credit = nullptr;
            bool ambiguous = false;
            for (auto r : routes.entries)
                if (r.hunter == hunter && r.route.endpoint != e.ep)
                    ambiguous = true;
            if (ambiguous)
                continue;
            for (auto& c : t.credits) {
                if (c.hunter == hunter) {
                    credit = &c;
                    break;
                }
                bool present = false;
                for (auto r : routes.entries)
                    if (r.hunter && r.hunter == c.hunter)
                        present = true;
                if (!present && (!credit || (credit->hunter && !c.hunter)))
                    credit = &c;
            }
            if (!credit)
                continue;
            pressure.Hit(hunter, credit->Accept(hunter, since, w), now);
        }
    }
    for (auto& lane : lanes) {
        auto& t = lane.trial;
        auto& pressure = lane.pressure;
        if (!t.round)
            continue;
        auto total = lane.Paid();
        if (host) {
            if (total > t.sent) {
                pressure.Hit(localId.load(), total - t.sent, now);
                t.sent = total;
            }
            if (now < t.refresh)
                continue;
            t.refresh = now + 2 * Second;
        } else {
            if (total == t.sent && (!t.echo || now < t.echo))
                continue;
            t.echo = total == t.sent ? 0 : now + Second / 3;
            t.sent = total;
        }
        Wire w{t.room, t.round, Magic, t.npc, host ? 0u : total - t.baseline, host ? 0u : t.stream};
        Libraries::Net::P2PSideSend(&w, sizeof(w));
    }
}
} // namespace Observe
void PS4_SYSV_ABI Goal(u8* goal, int id, float* life) {
    if (!hostHandle.load(std::memory_order_acquire) || !Plausible(goal))
        return;
    auto* ai = Read<u8*>(goal);
    auto* chr = Plausible(ai) ? Read<u8*>(ai + 0x558) : nullptr;
    auto* obs = Plausible(ai) ? Read<u8*>(ai + 0x560) : nullptr;
    if (!Plausible(chr) || !Plausible(obs))
        return;
    const auto npc = Read<u32>(chr + 0x70);
    if (!Observe::Register(Read<u32>(chr + 8), npc, reinterpret_cast<u64>(obs + 0x18)))
        return;
    const auto rules = Observe::tempo.load(std::memory_order_acquire);
    if (!rules)
        return;
    const auto& cfg = Observe::Tempo::presets[rules & 3];
    const float before = *life;
    const float after = cfg.Wait(id, before, rules >> 8, npc == 510000);
    if (after < before)
        *life = after;
}

// Prepare all four native continuations before changing a single instruction. The inactive
// path replays the displaced instructions without entering C++ or touching a game object.
bool Install(u64 base, u64 size) {
    using namespace Xbyak::util;
    if (size < 0x5540348 ||
        std::memcmp(g_base + 0x12ad0f4,
                    "\x48\x8d\x56\x20\x31\xc0\x48\x85\xf6\x48\x0f\x44\xd6\x74\x1c", 15) ||
        std::memcmp(g_base + 0x1a2bf9d, "\x4c\x89\xff\x44\x89\xf2\xe8\xc8\x14\xfe\xff\x4c\x89\xe9",
                    14))
        return false;
    constexpr u64 offsets[] = {0x12ad0f4, 0x1a2bfa3, 0x124ccac, 0x124d53c};
    s32 disp[4]{};
    for (int i = 0; i < 4; ++i) {
        const u64 off = offsets[i];
        auto* at = g_base + off;
        if (i >= 2 && std::memcmp(at - 8,
                                  i == 3 ? "\xc5\xfa\x11\x85\x48\xff\xff\xff\x49\x89\xfe\x31\xc9"
                                         : "\xc5\xfa\x11\x85\x44\xff\xff\xff\x49\x89\xfe\x31\xc9",
                                  13))
            return false;
        auto* stub = Hook::NearAlloc(base, size, 768);
        if (!stub || !Hook::Rel32(base + off + 5, reinterpret_cast<u64>(stub), disp[i]) ||
            !Hook::MakeWritable(at, 5))
            return false;
        Xbyak::CodeGenerator c(768, stub);
        auto resume = [&](u64 addr) {
            c.jmp(ptr[rip]);
            c.dq(addr);
        };
        Xbyak::Label orig;
        if (i >= 2) {
            // ecx is zeroed by the displaced instructions. Save all live registers on entry.
            c.mov(rcx, reinterpret_cast<u64>(&hostHandle));
            c.cmp(dword[rcx], 0);
            c.jne(orig, c.T_NEAR);
            c.mov(r14, rdi);
            c.xor_(ecx, ecx);
            resume(base + off + 5);
            c.L(orig);
            Hook::EmitHostCallStubWith(
                c, reinterpret_cast<void*>(&Goal), at, 5, base + off + 5,
                [i](Xbyak::CodeGenerator& code) {
                    code.lea(rdx, ptr[rbp - (i == 3 ? 0xb8 : 0xbc)]);
                },
                false);
        } else if (i == 1) {
            c.mov(rax, reinterpret_cast<u64>(&handle));
            c.cmp(dword[rax], 0);
            c.je(orig);
            c.mov(r8, ptr[rbp - 0x318]);
            c.mov(rax, reinterpret_cast<u64>(&Observe::Apply));
            c.jmp(rax);
            c.L(orig);
            c.mov(rax, base + 0x1a0d470);
            c.jmp(rax);
        } else {
            c.mov(rax, reinterpret_cast<u64>(&Observe::gate));
            c.mov(rax, qword[rax]);
            c.test(rax, rax);
            c.jz(orig, c.T_NEAR);
            Xbyak::Label select;
            c.cmp(rdi, rax);
            c.je(select, c.T_NEAR);
            c.cmp(rax, -1);
            c.jne(orig, c.T_NEAR);
            c.mov(rax, reinterpret_cast<u64>(&Observe::lanes[0]));
            for (auto& l : Observe::lanes)
                for (auto& a : l.actors) {
                    const auto off = int(reinterpret_cast<u64>(&a.observer) -
                                         reinterpret_cast<u64>(&Observe::lanes[0]));
                    c.cmp(rdi, qword[rax + off]);
                    c.je(select, c.T_NEAR);
                }
            c.jmp(orig);
            c.L(select);
            c.mov(rax, reinterpret_cast<u64>(&Observe::Select));
            c.jmp(rax);
            c.L(orig);
            c.lea(rdx, ptr[rsi + 0x20]);
            c.xor_(eax, eax);
            resume(base + off + 6);
        }

        c.ready();
        Hook::FlushCode(stub, c.getSize());
    }
    for (int i = 0; i < 4; ++i) {
        auto* at = g_base + offsets[i];
        at[0] = i == 1 ? 0xe8 : 0xe9;
        std::memcpy(at + 1, &disp[i], 4);
        Hook::FlushCode(at, 5);
    }
    return true;
}

// Game-thread walk of the loaded actor lists, with the same limits as the game's
// character tables. Only live bar owners and known shared-health bodies are retained.
void FindBosses(const u32 (&bars)[3], Scope::Group (&groups)[3], Scope::Actor (&linked)[16],
                unsigned& used) {
    u8* mgr = Read<u8*>(g_base + WorldChrRva);
    u8* blocks = Plausible(mgr) ? Read<u8*>(mgr + 8) : nullptr;
    if (!Plausible(blocks))
        return;
    const int limit = std::clamp(Read<s32>(blocks + 0x18), 0, 62) + 2;
    int remaining = 16384;
    for (int block = 0; block < limit && remaining > 0; block++) {
        u8* set = Read<u8*>(mgr + 0x850 + 8 * block);
        int count = Plausible(set) ? Read<s32>(set) : 0;
        u8* entries = count > 0 && count <= 0x4000 ? Read<u8*>(set + 8) : nullptr;
        if (!Plausible(entries))
            continue;
        count = std::min(count, remaining);
        remaining -= count;
        for (int j = 0; j < count; j++) {
            auto* chr = Read<u8*>(entries + 0x38 * j);
            if (!Plausible(chr))
                continue;
            const u32 h = Read<u32>(chr + 8);
            if (!Scope::Valid(h))
                continue;
            const u32 npc = Read<u32>(chr + 0x70);
            if (h == bars[0] || h == bars[1] || h == bars[2]) {
                if (ChrHp(chr) > 0)
                    groups[h == bars[0] ? 0 : h == bars[1] ? 1 : 2].bar = {h, npc, chr};
            } else if (used < 16 && Scope::Owner(npc) && Read<u8*>(chr) == g_base + 0x538ebc0 &&
                       ChrHp(chr) > 0) {
                linked[used++] = {h, npc, chr};
            }
        }
    }
}

s64 sample{};
u32 previous[3]{};
u64 activeRoom{};
void Stop() {
    if (!activeRoom)
        return;
    Observe::Reset();
    sample = 0;
    activeRoom = 0;
    std::fill_n(previous, 3, 0u);
}

void Tick(s64 now, int n) {
    if (!installed)
        return;
    if (!n || !g_latched || !g_active.load(std::memory_order_relaxed))
        return Stop();
    const auto room = g_room_id.load(std::memory_order_relaxed);
    const auto policy = VR::Coop::CurrentDifficulty();
    const unsigned index = Observe::Tempo::Index(policy);
    if (!index || !room || room != g_party.roster.room || Loading() || ReturningToTitle())
        return Stop();
    u32 bars[3]{};
    auto* menu = Read<u8*>(g_base + MenuManRva);
    if (Plausible(menu))
        for (int i = 0; i < 3; ++i) {
            u32 h = Read<u32>(menu + 0x165c + 0x14 * i);
            if (Scope::Valid(h) && (i < 1 || bars[0] != h) && (i < 2 || bars[1] != h))
                bars[i] = h;
        }

    if (!bars[0] && !bars[1] && !bars[2])
        return Stop();
    auto* ply = MainPlayer();
    const bool owner = g_party.roster.local_owner;
    const u32 hunter = Plausible(ply) ? Read<u32>(ply + 8) : 0;
    const u32 lastHunter = Observe::localId.load(std::memory_order_relaxed);
    if (!Scope::Valid(hunter) || (owner ? (SessionState() != 3 || LocalType() != 0)
                                        : (SessionState() != 6 || LocalType() != 1)))
        return Stop();
    if (activeRoom != room || host != owner || index != Observe::preset ||
        (lastHunter && lastHunter != hunter))
        Stop();
    activeRoom = room;
    host = owner;
    Observe::preset = index;
    if (Observe::seats != policy.guests + 1 || !std::equal(bars, bars + 3, previous)) {
        Observe::seats = policy.guests + 1;
        std::copy_n(bars, 3, previous);
        sample = 0;
    }
    // Sample confirmed routes and character lists twice per second. Only the small player
    // list needs a live health check. Read animation changes between samples during focus.
    if (host) {
        if (now >= sample)
            Observe::roster.Confirm(now);
        Observe::UpdateLife(now);
    }
    if (handle.load() && host &&
        (now >= sample || Observe::lanes[0].pressure.chosen || Observe::lanes[1].pressure.chosen ||
         Observe::lanes[2].pressure.chosen)) {
        Core::Memory::Instance()->TryVisitCpuRanges([&](auto read, auto) {
            for (unsigned i = 0; i < 3; ++i) {
                auto& lane = Observe::lanes[i];
                if (lane.address && bars[i] == lane.trial.boss &&
                    (now >= sample || lane.prefer.load()))
                    lane.Action(read);
            }
            return true;
        });
    }
    if (now >= sample) {
        sample = now + Second / 2;
        Scope::Group groups[3]{};
        Scope::Actor linked[16]{};
        unsigned used = 0;
        FindBosses(bars, groups, linked, used);
        int types[3]{-1, -1, -1};
        bool visited = false;
        Core::Memory::Instance()->TryVisitCpuRanges([&](auto read, auto) {
            visited = true;
            return Scope::WithTable(
                Read<u64>(g_base + 0x5540340), read, [&](auto bytes, size_t rows) {
                    for (int i = 0; i < 3; ++i)
                        if (groups[i].bar.id)
                            types[i] = Scope::TypeOf(bytes, rows, groups[i].bar.npc);
                });
        });
        u32 h = 0;

        for (unsigned i = 0; i < 3; ++i) {
            auto& lane = Observe::lanes[i];
            auto& group = groups[i];
            const auto bar = group.bar;
            const u32 key = Scope::Key(bar.npc, i);
            // A busy memory lock isn't the end of a fight. Reuse only the exact previously
            // verified, still living actor. Never carry it across a load, room or bar change.
            const bool retained = !visited && bar.id && key && lane.trial.room == room &&
                                  lane.trial.boss == bar.id && lane.trial.npc == key &&
                                  lane.address == reinterpret_cast<u64>(bar.chr);
            if (!bar.id || !key || (!retained && !Scope::Eligible(bar.npc, types[i]))) {
                if (lane.trial.boss)
                    lane.Reset();
                continue;
            }
            for (unsigned j = 0; j < used; ++j)
                group.Link(linked[j]);
            Transform center{};
            const bool ok = host && !group.count && ReadTransform(bar.chr, center);
            if (lane.address && lane.address != reinterpret_cast<u64>(bar.chr))
                lane.Reset();
            // A group with a shared health pool cannot identify an individual damage leader.
            // Keep the fallen-hunter filter but never steer all bodies onto the same player.
            lane.Publish(bar.id, key, now, ply, ok ? &center : nullptr);
            lane.address = reinterpret_cast<u64>(bar.chr);
            lane.actors[0].Bind(Observe::Token(bar.id, bar.npc));
            for (unsigned j = 0; j < 4; ++j) {
                auto a = group.members[j];
                lane.actors[j + 1].Bind(Observe::Token(a.id, a.npc));
            }
            if (!h)
                h = bar.id;
        }
        handle.store(h, std::memory_order_release);
        hostHandle.store(host ? h : 0, std::memory_order_release);
        if (h)
            Observe::Refresh();
        else if (Observe::localId.load())
            Observe::Reset();
    }
    if (handle.load())
        Observe::Dispatch(now);
}
} // namespace BossCombat
