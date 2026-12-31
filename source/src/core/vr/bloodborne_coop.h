// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "common/types.h"

namespace VR::Coop { struct HunterRoutes; }
namespace VR::CoopVial { struct Sent; }

// Co-op (the game's own online play, through shadNet and the game's own server protocol): what
// this build adds on top of the game's netcode.
namespace VR::Bloodborne {

void InstallCoop(u64 base, u64 size);
// Once a game update, on the game's main thread, with the main player.
void CoopTick(u8* chr);
// A player of this session shows no sign of drawing our arms (a build without the arm frames, plain
// shadPS4): our swings then press R1 / R2, so he sees the game's own attack. Any thread.
[[nodiscard]] bool CoopPlainPeer();
// Another player is in this game now (we summoned, or we were summoned): what only works alone
// stands down (a visceral's slowed world: the user, 2026-12-09; its victim stays held and its
// camera stays).
[[nodiscard]] bool CoopInSession();
Coop::HunterRoutes CoopHunterRoutes(s64 now);
void CoopVialGlow(const CoopVial::Sent& sent, s64 now, bool delayed_cut);

// A throw as the VR player threw it (bloodborne_quickitems.cpp). The game's netcode has the
// other players' games make the projectile again from the thrower's hunter, with the game's own
// speed and line: the real start, velocity and gravity go beside it and are put on that copy.
// CoopLaunchPacket: a side-channel packet that is a launch (receive thread; false: not one).
bool CoopLaunchPacket(u32 addr, u16 port, s64 peer_since, const u8* data, size_t size);
// CoopBurstPacket: a Molotov throw ID or a shot or lash naming that throw.
bool CoopBurstPacket(u32 addr, u16 port, s64 peer_since, const u8* data, size_t size);
// Once a game update (game thread): launches that arrived after their projectile.
void CoopLaunchTick();
// With VR off: the launch hook for the other players' projectiles alone, and who we are.
void InstallFlatCoopLaunch(u64 base, u64 size);
void CoopSetOurHandle(u32 handle);
[[nodiscard]] u32 CoopOurHandle(); // (0 until the flat tick has seen the hunter)
// The game's own held effect of a quick item (-1: none, or its table is not known here).
[[nodiscard]] s32 CoopHeldFfx(s32 goods);
// The quick items the other players hold in their left hands right now (their hunters here, the
// goods ids): the quick items' render tick draws them. Returns how many (0: one load, no lock).
struct CoopHeldItem {
    u8* chr;
    s32 goods;
    u8 peer_slot; // stable even when another player puts an item away
};
int CoopRemoteHeld(CoopHeldItem* out, int max);
// One of our features wrote an enemy's health down itself (the Amygdalan Arm's latch): the other
// players' games write it too (the game does not carry such a write; measured 2026-12-09). Nothing
// when nobody else is here.
void CoopEnemyHealthDown(u32 handle, s32 amount);
// The Amygdalan Arm's hooked enemy, limp on its tether: what the holder's hand does with it, for
// the other games' own ragdoll of it (core/vr/coop_pose.h EnemyTether). Positions from the enemy's
// place at the start, in the game's metres.
struct CoopTether {
    bool begin{false}, held{false}, clear{false};
    float grip[3]{}, velocity[3]{}, lever[3]{}, contact[3]{}, launch[3]{}, pelvis[3]{};
    float scale{1.0f}, rope{0.0f}, power{1.0f};
    int strength{0};
};
void CoopEnemyTether(u32 handle, const CoopTether& tether);
// A kill that went limp at once and was thrown by the blow on this game (the kill ragdoll), for
// the other games' copies. Positions from the enemy's place, the game's metres.
struct CoopKill {
    bool blade{false}, stake_blast{false}, spear_shot{false}, charged{false}, swing{false};
    bool extra_impact{false};
    int push{0}; // VR::Ragdoll::PushAttack
    float hit[3]{}, killer[3]{}, blade_vel[3]{};
    float hit_speed{0.0f}, tip_speed{0.0f};
};
void CoopEnemyKilled(u32 handle, const CoopKill& kill);
// The Moonlight Sword's burst threw an enemy back (`dx`, `dz` the way) and staggered it on this game,
// for the other games' copies.
void CoopEnemyBurst(u32 handle, float dx, float dz, float metres);
// Where an enemy stands after its living ragdoll on this game, for the other games' copies.
void CoopEnemyPlace(u32 handle, float x, float y, float z);
// The time one of our features runs an enemy at this update (a hold: 0, a visceral's slow motion),
// when it is not 1: the other players' games run it the same while these keep coming. Any thread.
void CoopEnemyRateNote(u8* chr, float rate);
// One of our features threw an enemy into its living ragdoll (a hammer's knockdown, the Arm's
// fling): where it was struck from its root and the velocity (m, m/s, the game's space).
void CoopEnemyThrown(u32 handle, float ox, float oy, float oz, float vx, float vy, float vz);

} // namespace VR::Bloodborne
