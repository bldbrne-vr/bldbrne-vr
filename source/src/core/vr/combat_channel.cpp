// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.

#include <array>
#include <cmath>
#include <atomic>
#include <mutex>
#include <limits>

#include "core/vr/combat_channel.h"
#include "core/vr/gun_aim.h"
#include "core/vr/seqlock.h"

namespace VR::Combat {

namespace {

SeqLock<SawRequest> g_saw_request;
SeqLock<SawContact> g_saw_contact;
SeqLock<WheelSpin> g_wheel_spin;
SeqLock<GunPull> g_pull;
SeqLock<GunStatus> g_status;
std::atomic<s64> g_last_reload_shot_ns{0};
SeqLock<MeleeWindow> g_melee_window;
SeqLock<MeleeWindow> g_melee_window_left;
SeqLock<MeleeStatus> g_melee_status;
SeqLock<MeleeTelegraph> g_melee_telegraph;
SeqLock<TransformPull> g_transform_pull;
SeqLock<FurnaceQuench> g_furnace_quench;
// Positive = paid coat. Negative even = awaiting HP charge, negative odd = wave in flight.
// Both transient states carry the same generation as the paid coat.
constexpr auto MaxCoat = std::numeric_limits<std::int64_t>::max() / 2;
constexpr bool ValidCoat(std::int64_t coat) { return coat > 0 && coat <= MaxCoat; }
std::atomic<std::int64_t> g_chikage_blood{};
// The coat whose first-hit bonus a swing took, and that swing (its every hit has it).
std::mutex g_chikage_first_mutex;
std::int64_t g_chikage_first_coat{};
std::uint32_t g_chikage_first_serial{};
SeqLock<TransformStatus> g_transform_status;
SeqLock<BladeShot> g_blade_shot;

template <typename T>
struct EventQueue {
    std::mutex mutex;
    std::array<T, 64> ring{};
    u32 head{0}; // the oldest
    u32 count{0};

    void Push(const T& event) {
        std::scoped_lock lock{mutex};
        if (count >= ring.size()) {
            return;
        }
        ring[(head + count) % ring.size()] = event;
        ++count;
    }

    u32 Poll(T* out, u32 max) {
        std::scoped_lock lock{mutex};
        u32 n = 0;
        while (n < max && count > 0) {
            out[n++] = ring[head];
            head = (head + 1) % ring.size();
            --count;
        }
        return n;
    }
};

EventQueue<GunEvent>& Events() {
    static EventQueue<GunEvent> queue;
    return queue;
}

EventQueue<MeleeEvent>& MeleeEvents() {
    static EventQueue<MeleeEvent> queue;
    return queue;
}

EventQueue<TransformEvent>& TransformEvents() {
    static EventQueue<TransformEvent> queue;
    return queue;
}

EventQueue<EvadeEvent>& EvadeEvents() {
    static EventQueue<EvadeEvent> queue;
    return queue;
}

} // Anonymous namespace

void PublishSawRequest(const SawRequest& request) {
    g_saw_request.Store(request);
}

bool LatestSawRequest(SawRequest& out) {
    return g_saw_request.Load(out);
}

void PublishSawContact(const SawContact& contact) {
    g_saw_contact.Store(contact);
}

bool LatestSawContact(SawContact& out) {
    return g_saw_contact.Load(out);
}

void PublishWheelSpin(const WheelSpin& spin) {
    g_wheel_spin.Store(spin);
}

bool LatestWheelSpin(WheelSpin& out) {
    return g_wheel_spin.Load(out);
}

void PublishBladeShot(const BladeShot& shot) {
    g_blade_shot.Store(shot);
}

bool LatestBladeShot(BladeShot& out) {
    return g_blade_shot.Load(out);
}

void PublishGunPull(const GunPull& pull) {
    g_pull.Store(pull);
}

bool LatestGunPull(GunPull& out) {
    return g_pull.Load(out);
}

void PublishGunStatus(const GunStatus& status) {
    g_status.Store(status);
}

bool LatestGunStatus(GunStatus& out) {
    return g_status.Load(out);
}

void PushGunEvent(const GunEvent& event) {
    // Keep continuous-fire emissions in the feedback queue, but never let one empty a
    // pistol chamber (including when observed late, after switching away from the sprayer).
    if (!Gun::ContinuousFire(static_cast<Gun::Family>(event.family)) &&
        ((event.kind == GunEventKind::Fired && event.a > 0.0f) ||
         event.kind == GunEventKind::GameShot)) {
        s64 previous = g_last_reload_shot_ns.load(std::memory_order_relaxed);
        while (event.ns > previous &&
               !g_last_reload_shot_ns.compare_exchange_weak(previous, event.ns,
                                                        std::memory_order_relaxed)) {}
    }
    Events().Push(event);
}

s64 LatestReloadShotNs() {
    return g_last_reload_shot_ns.load(std::memory_order_relaxed);
}

u32 PollGunEvents(GunEvent* out, u32 max) {
    return Events().Poll(out, max);
}

void PublishMeleeWindow(const MeleeWindow& window) {
    g_melee_window.Store(window);
}

bool LatestMeleeWindow(MeleeWindow& out) {
    return g_melee_window.Load(out);
}

void PublishMeleeWindowLeft(const MeleeWindow& window) {
    g_melee_window_left.Store(window);
}

bool LatestMeleeWindowLeft(MeleeWindow& out) {
    return g_melee_window_left.Load(out);
}

static bool WindowIdle(const SeqLock<MeleeWindow>& channel, std::int64_t now, std::int64_t max_age) {
    MeleeWindow w{};
    return channel.Load(w) ? !w.open || now - w.ns > max_age : channel.Count() == 0;
}

bool MeleeRightIdle(std::int64_t now, std::int64_t max_age) {
    return WindowIdle(g_melee_window, now, max_age);
}

bool MeleeHandsIdle(std::int64_t now, std::int64_t max_age) {
    return MeleeRightIdle(now, max_age) && WindowIdle(g_melee_window_left, now, max_age);
}

void PublishMeleeTelegraph(const MeleeTelegraph& telegraph) {
    g_melee_telegraph.Store(telegraph);
}

bool LatestMeleeTelegraph(MeleeTelegraph& out) {
    return g_melee_telegraph.Load(out);
}

void PublishMeleeStatus(const MeleeStatus& status) {
    g_melee_status.Store(status);
}

bool LatestMeleeStatus(MeleeStatus& out) {
    return g_melee_status.Load(out);
}

void PushMeleeEvent(const MeleeEvent& event) {
    MeleeEvents().Push(event);
}

u32 PollMeleeEvents(MeleeEvent* out, u32 max) {
    return MeleeEvents().Poll(out, max);
}

void PublishTransformPull(const TransformPull& pull) {
    g_transform_pull.Store(pull);
}

bool LatestTransformPull(TransformPull& out) {
    return g_transform_pull.Load(out);
}

void PublishFurnaceQuench(const FurnaceQuench& quench) {
    g_furnace_quench.Store(quench);
}

bool LatestFurnaceQuench(FurnaceQuench& out) {
    return g_furnace_quench.Load(out);
}

void PublishChikageBlood(const ChikageBlood& blood) {
    const auto coat = blood.until_ns;
    g_chikage_blood.store(ValidCoat(coat) ? -2 * coat : 0, std::memory_order_relaxed);
}

std::int64_t ChikageAuraCoat(bool& pending) {
    const auto state = g_chikage_blood.load(std::memory_order_relaxed);
    pending = state < 0 && (state & 1) == 0;
    return pending ? -(state / 2) : std::max<std::int64_t>(0, state);
}

bool ActivateChikageBlood(std::int64_t coat) {
    if (!ValidCoat(coat)) return false;
    auto pending = -2 * coat;
    return g_chikage_blood.compare_exchange_strong(pending, coat, std::memory_order_relaxed);
}

bool LatestChikageBlood(ChikageBlood& out) {
    out.until_ns = g_chikage_blood.load(std::memory_order_relaxed);
    return out.until_ns > 0;
}

bool ReserveChikageWave(std::int64_t coat, std::int64_t now) {
    if (!ValidCoat(coat) || coat <= now) return false;
    const auto reserved = -2 * coat - 1;
    return g_chikage_blood.compare_exchange_strong(coat, reserved, std::memory_order_relaxed);
}

void FinishChikageWave(std::int64_t coat, bool fired) {
    if (!ValidCoat(coat)) return;
    auto reserved = -2 * coat - 1;
    g_chikage_blood.compare_exchange_strong(reserved, fired ? 0 : coat, std::memory_order_relaxed);
}

bool ChikageBloodBonus(std::int64_t coat, std::int64_t now, float damage, std::uint32_t serial) {
    if (!(damage > 0 && std::isfinite(damage) && ValidCoat(coat) && coat > now &&
          g_chikage_blood.load(std::memory_order_relaxed) == coat))
        return false;
    std::scoped_lock lock{g_chikage_first_mutex};
    if (g_chikage_first_coat != coat) {
        g_chikage_first_coat = coat;
        g_chikage_first_serial = serial;
        return true;
    }
    return g_chikage_first_serial == serial;
}

void PublishTransformStatus(const TransformStatus& status) {
    g_transform_status.Store(status);
}

bool LatestTransformStatus(TransformStatus& out) {
    return g_transform_status.Load(out);
}

void PushTransformEvent(const TransformEvent& event) {
    TransformEvents().Push(event);
}

u32 PollTransformEvents(TransformEvent* out, u32 max) {
    return TransformEvents().Poll(out, max);
}

void PushEvadeEvent(const EvadeEvent& event) {
    EvadeEvents().Push(event);
}

u32 PollEvadeEvents(EvadeEvent* out, u32 max) {
    return EvadeEvents().Poll(out, max);
}

} // namespace VR::Combat
