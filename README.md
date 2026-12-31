<!--
SPDX-FileCopyrightText: 2026 shadPS4 Emulator Project
SPDX-FileCopyrightText: 2026 BB-VR contributors
SPDX-License-Identifier: GPL-2.0-or-later
-->

<p align="center">
  <img src="assets/icon.png" alt="Bldbrne-VR icon" width="180">
</p>

# Night of the Hunt VR

An unofficial, independent VR mod for Bloodborne. No game files are included.

## Download

You can download the portable version or use the Windows installer.

- [Portable (ZIP)](https://github.com/bldbrne-vr/bldbrne-vr/releases/latest/download/Bldbrne-VR-win-Portable.zip)
- [Installer (Windows)](https://github.com/bldbrne-vr/bldbrne-vr/releases/latest/download/Bldbrne-VR-win-Setup.exe)

You can also check the [**VR Setup/Beginner’s Guide**](https://docs.google.com/document/d/1f0WRNCToFrngMoaiwINkvxm18-zY8slWpvEEiVMvZBQ) (by Chip) for help getting started.

## Supported game version

Bloodborne for PS4, version 1.09. Tested with CUSA03173 and CUSA00900.

## How to use

1. Install the mod (or extract the portable ZIP) and open `Bldbrne-VR.exe`.
2. Connect your headset and start your VR software.
3. Choose your **Game folder** — the Bloodborne 1.09 folder containing `eboot.bin`.
4. **Have an existing save from shadPS4?** Choose its home folder under **Saves folder (optional)**. Otherwise, skip this step: your saves stay with the mod.
5. Launch the game, put on your headset, and enjoy the hunt!

**No separate shadPS4 is needed.** The mod ships its own VR build of shadPS4 and always uses it; it is updated together with the launcher.

Weaker graphics card, or the game crashes often? Tick **Simplified Rendering** on the Play page (some AMD cards start with it on).

The first start builds the game's shaders before you play (after an update, the VR ones once more); The Old Hunters' are included if you own it. Existing saves are used in place; use **Save backups** in the launcher to back them up before playing.

## Linux

Night of the Hunt VR also runs natively on x86-64 Linux, with any OpenXR runtime (SteamVR, Monado). There is no Windows compatibility layer in between. Start your VR software, open the launcher, choose your game folder and launch.

[Running and building on Linux](source/launcher/linux/README.md) lists the requirements, the build commands and the packaging.

## Reimagined for VR

- **Seamless co-op for up to 4 hunters.** Ring the Beckoning Bell and explore Yharnam together without multiplayer fog walls between areas.
- **Perform visceral attacks.** Parry, feel a heartbeat in your palm, then drive your blade in and rip it free.
- **Shoot Molotovs mid-air.** Throw one yourself or have a friend set up the shot.
- **Wear a hunter’s watch.** Check your health, stamina, Blood Vials and bullets on your left wrist. Every pair of gloves has its own watch.
- **Awaken the Holy Moonlight Sword.** Hold it in both hands to light it up. The fifth hit bursts and throws enemies back.
- **Crack a whip.** Spin the Threaded Cane overhead or unfurl the Beast Cutter’s chain with a wide swing.
- **Hook, yank and throw.** Catch enemies with the Amygdalan Arm and fling them across the street.
- **Call for an airstrike.** Overdraw Simon’s Bowblade and fire skyward to rain down 14 arrows.
- **Send limbs flying.** Finishing blows with the Hunter Axe, Beast Claw or Burial Blade in scythe form can dismember enemies.
- **Return fire with your blade.** Time your swing to send a bullet back at the shooter.
- **Fire up the Boom Hammer.** Pump the grip and slap the hammerhead to ignite the furnace.
- **Heal on the move.** Grab a Blood Vial from your belt and inject it into your thigh.
- **Arcade mode.** If the Soulsborne experience is too hard, try Arcade mode.

## Controls

Open **Controls** in the launcher for a diagram of your controllers, or choose **VR → Show VR controls** in the game menu. The launcher's **VR interactions** tab lets you search for a weapon or item by name.

These are the defaults for **Motion** controls with the left stick for movement and **Original** two-handed controls. The button names below are for Quest Touch controllers.

### Left controller

| Action | What to do |
| --- | --- |
| Move and sprint | Push the left stick to walk. Click it while moving to sprint. Centre it to stop sprinting. |
| Shoot or parry | Aim the barrel and pull the left trigger. To parry, shoot just before the enemy's blow lands. |
| Heal | Reach over your **right shoulder** with your **left hand** or reach for the vial pouch on your belt. Squeeze and hold the left grip, then bring the vial to your wrist or body. Release to put an unused vial back. |
| Quick items | Press **X** or briefly squeeze the left grip away from your body. Move your hand until the item lights up, then squeeze and hold the grip to take it. Pull the trigger to use most items. |
| Open the menu or recenter | Use **Y** on SteamVR and Virtual Desktop's VDXR, or **Menu** on Meta Link. Tap to open the menu. To recenter, look straight ahead, centre both sticks and hold the button for about 0.7 seconds. |

**Want X to draw a Blood Vial?** Go to **VR → Controls → X button** and choose **Vial**. The default is **Fan menu**.

### Right controller

| Action | What to do |
| --- | --- |
| Attack | Swing or thrust. No button needed. |
| Heavy or charged attack | On most weapons, hold the right trigger until the first tick and swing briskly for a heavy. Wait for the triple buzz before swinging for a fully charged attack. |
| Transform | Squeeze the right grip. Some weapons need a second hand or a gesture. See [Physical actions](#physical-actions). |
| Turn and lock on | Move the right stick left or right to turn. Click and release it to lock on or unlock. With **Optimized** two-handed controls, the click transforms your weapon instead. |
| Dodge, roll or jump | Press **A** to dodge. While moving, press **A + B** together to roll. If locked on, you’ll quickstep instead. Sprint forward and press **A** or click the left stick again to jump. |
| Interact | Press **B** to pick up items, talk, open doors or use a lamp. In menus, **A** confirms and **B** goes back. |
| Items and Blood Bullets | Flick the right stick down to cycle items. Hold it up for half a second to trade health for five Blood Bullets. |

### Physical actions

- **Switch weapons.** Bring your right hand to your right shoulder and tap **B**, or your left hand to your left shoulder and tap **Y**. Hold the button there for about 0.4 seconds to go unarmed. Tap again to draw your weapon.
- **Use both hands.** On weapons like the Hunter Axe, hold the right grip to see where to grab, then place your left hand on the handle and squeeze the left grip. Release both grips to let go. For the Whirligig Saw, grab the handle directly.
- **Perform a visceral attack.** After a successful parry, move in close. When you feel a heartbeat in your right hand, thrust straight into the enemy and pull back.
- **Throw a Molotov.** Swing your left hand and release the grip mid-throw. Let go gently to put it back.
- **Coat your weapon.** Rub Fire Paper, Bolt Paper or the Empty Phantasm Shell along the blade.
- **Dodge with your body.** Lean, step aside or duck. In standing mode, a quick lean or duck just before impact can briefly protect you.
- **Adjust your grip.** Stand still and hold **A + B** until the weapon freezes. Reposition your hand and release to save, or pull the right trigger to reset.
- **Open the gesture menu.** Hold **Y** and press **B**.
- **Pull a lever.** Grab it with either grip and pull.

Hold both stick clicks for one second to switch between **Motion** and **Buttons**. See the [full controls and weapon guide](CONTROLS.md) for paired blades, special attacks, physical gestures and alternate layouts.

### Playing with a gamepad

On the launcher's **Play** page, choose **Gamepad, first person** or **Gamepad, third person**. Both use Bloodborne's standard gamepad controls.

- **First person** — Use the right stick to turn. Hold it back to turn around.
- **Third person** — Use the right stick to move the camera. Hold **L3** and move the right stick up or down to zoom.
- **Menu and recenter** — Tap **Options** (Xbox **Menu**) to open the menu or bring up the cutscene skip prompt. Hold for about 0.7 seconds to recenter, or for 2.5 seconds on the virtual screen to return to VR.
- **VR settings** — Open the **VR** tile in the game menu. Use **L1/R1** to change tabs and **L2/R2** to change values.

## Options

The launcher's **VR settings** has the same tabs as the in-game VR page, plus Graphics and Extras. Choose **Save settings**, or launch to apply changes. Defaults are for a new setup; settings you changed are kept. **Play style** and **Simplified Rendering** are on the Play page.

<details>
<summary>You</summary>

| Option | Default | What it does |
| --- | --- | --- |
| **Height** | As the hunter | As the hunter: his eye height. As the player: your real height (from the headset's floor). |
| **Adjust height** | 0 cm | Taller or shorter, from the choice above. Also corrects a floor that is a few cm off. |
| **World size (eye distance)** | Headset | A smaller eye distance makes the world look larger. |
| **Hunter's body** | Full | See the hunter's whole body, only his hands and forearms, or only his hands. |
| **Body near your eyes** | Fade | Full body only: fade his coat where it comes close to your eyes. |
| **Tracked posture** | Lean | Lean keeps the spine's length as you move your head. |
| **Skip ladder climbs** | On | Long ladders: the screen goes dark while he climbs to the end. |

</details>

<details>
<summary>Controls</summary>

| Option | Default | What it does |
| --- | --- | --- |
| **Move with** | Left stick | Which thumb walks. Also swaps stick clicks and face-button actions; your right hand still holds the blade. |
| **Turning** | Snap 30° | Turn in fixed steps (snap) or continuously (smooth). |
| **Control style** | Motion | Motion: swing to attack. Buttons: the classic layout. |
| **Stance** | Standing | Seated: smaller swings and throws, the lap counts for the vial. |
| **Vibration** | 7 / 10 | Strength of every vibration. 0 turns it off. |
| **Blood Vial** | Stab to inject | Stab the vial into your wrist, or use a button. |
| **X button** | Fan menu | Fan menu: opens and closes your quick items. Vial: readies a Blood Vial to stab. |
| **Gun laser** | Off | A thin line from the gun's barrel. |
| **Grip adjust** | On | Stand still and hold A+B for about 1.2 seconds to set how the weapon sits in your hand. |

</details>

<details>
<summary>Combat</summary>

| Option | Default | What it does |
| --- | --- | --- |
| **Solid weapons** | On | Stop at walls and each other. Weapons only: just each other. |
| **Blade sounds** | On | Your weapons ring when they meet; draw one along the other to sharpen it. |
| **Riposte burst** | On | A visceral's rip flashes the view black, red and white with ink outlines, for under a second. |
| **Ragdoll** | Normal | An enemy your blade kills goes limp at once, thrown by your swing. Off: its death animation. |
| **Two-handed controls** | Original | Optimized: the stick transforms, the left trigger grabs (hold, or toggle). |
| **Grip guide** | On | Hold the right grip to show where your left hand can grab. |
| **Flick to reload** | Wrist flick | After a shot, release the trigger and flick the muzzle up (or down sharply) to reload. |
| **VR Grab attacks** | Off | Stay in VR during enemy grabs. The view follows the hunter. |

</details>

<details>
<summary>Items & world</summary>

| Option | Default | What it does |
| --- | --- | --- |
| **Item access** | Grip + Body | No Grip: the left grip no longer opens the item menu (grabbing and holding still work). No Body: no body pouches. |
| **Quick item menu** | Fan A | Fan A (gothic panes) or B (brass): reach toward an item from where the menu opened; pull away to close. Boxes: your fist on an item picks it. |
| **Shoulder vial** | On | Reach over your right shoulder with the left hand and squeeze the grip to draw a vial. |
| **Shoulder weapon switch** | On | B at the right shoulder / Y at the left: tap to switch, hold about 0.4 seconds for unarmed. |
| **VR interactions** | Immersive | Doors and chests open, lamps light and knocks on doors are answered without pulling you out of your eyes. Flat: the hunter's own animations. |
| **Physical levers** | On | Grip a lever with either hand and pull. |
| **Lamp rest & travel** | On | Rest, refill and travel between lit lamps. Offline only. Experimental. |
| **Physical summon bell** | On | First person: B draws the bell; shake it to summon. B again cancels. |
| **Doll respec** | On | The Doll lets you move points between attributes for free at the same level (minimums 7/8/9/9/5/6). |

</details>

<details>
<summary>HUD & feedback</summary>

| Option | Default | What it does |
| --- | --- | --- |
| **Health & stamina** | Wrist gauge | On your wrist, or in the corner like the game. |
| **Low-health warning** | On | A heartbeat in both hands and dark edges when your health is low. |
| **Echoes & Insight** | Look down | Look down: they show when you look down at your feet. |
| **Hit flash** | On | The edges of your view flash red when you are hit. |
| **HUD size** | Medium | The size of the health bars, items and prompts. |
| **Low-health edges** | Medium | A red edge below 30% health; it takes priority over the exhaustion color. |
| **Exhaustion color** | On | Colors soften briefly at exhausted stamina, then fade back. |
| **Health bars** | Bosses only | Bosses only: the boss's bar near the top. All: also over enemies you hit. |

</details>

<details>
<summary>Picture</summary>

| Option | Default | What it does |
| --- | --- | --- |
| **Anti-aliasing** | SMAA | Game FXAA, dual-eye SMAA, or None. |
| **Distant detail** | Performance | Performance uses the game's simpler distant models; Balanced adds detail; Quality keeps full models at a higher cost. |
| **Contrast / Saturation / Gamma** | 0% | Light and dark separation, color intensity (-100 is monochrome) and midtone brightness. 0 is unchanged. |
| **Foveated rendering** | Auto | Less detail toward the lens edges for more FPS. |
| **Water reflections** | On | Off leaves out the scene mirrored in water for more FPS where there is water. |
| **Far shadows** | Reduced | Reduced skips the farthest shadows for more FPS in big areas. |

</details>

<details>
<summary>Difficulty</summary>

| Option | Default | What it does |
| --- | --- | --- |
| **Extra health** | +10% | More maximum health for the hunter. |
| **Longer dodge invincibility** | Off | Extra invincibility after a quickstep or roll, in 1/30-second steps. Does not apply to backsteps. |
| **Light attack stamina** | 80% | Light swing cost. Strong swings cost 100%; low stamina makes them light. |
| **Damage dealt** | 0% | Your attack damage, from -60% to +30%. |

</details>

<details>
<summary>Graphics</summary>

| Option | Default | What it does |
| --- | --- | --- |
| **Scaling** | 0% (headset resolution) | Resolution relative to what the headset requests. Higher is sharper and costs more. |
| **Upscaler** | Off | Renders smaller, then reconstructs both eyes: DLSS (NVIDIA RTX), FSR 4, FSR 4.1.2 (AMD RX 6000 and newer) or FSR 3.1.5. Applies at the next start. |
| **Quality preset** | Balanced | How small it renders before upscaling, from Ultra Performance to Ultra Quality. |
| **Foveated upscale** | Medium | DLSS or FSR works only the middle of each eye and a lighter pass smooths the edges, for more frames. Off: the whole eye. |
| **Native stereo eyes** | Auto | Multiview: the driver repeats each draw. Layers: each eye on its own, which fixes a white right eye on AMD RX 6000 cards. Auto picks for your card. |

</details>

<details>
<summary>Extras</summary>

| Option | Default | What it does |
| --- | --- | --- |
| **Camera** | First person | The starting perspective. Third person turns the VR body off. |
| **Scenes on a screen** | On | Viscerals, grabs, levers and ladders play from the game's camera on a virtual screen. Off: they stay in first person. |

</details>

The in-game VR page also has **Show VR controls**, a picture of what each button does on your controllers or gamepad.

---

## Source

A source snapshot is in [source](source).

## Affiliation and rights

Night of the Hunt VR is an independent fan project. It is not affiliated with, endorsed, sponsored, or approved by Sony Interactive Entertainment, Sony Group Corporation, FromSoftware, or the shadPS4 project.

Bloodborne and PlayStation are trademarks of Sony Interactive Entertainment. Rights in Bloodborne and its game content remain with Sony and the respective rights holders. Other names and trademarks belong to their respective owners. No ownership of those rights is claimed by this project.

No game files are included. You must provide your own lawfully obtained copy of Bloodborne. Please do not request or share game files here.

shadPS4's code is licensed under the GPL (v2.0 or later). This project's own work is offered under the [General Purpose Training License 1.0](source/LICENSES/LicenseRef-GPTL-1.0.txt) (GPTL 1.0, <https://gptl.ai>): the launcher and its tools under GPTL 1.0, and this project's files inside the emulator under their GPL-family licence or GPTL 1.0, at your option (files that hold work adapted from other projects keep their GPL-family licence alone). For the details, third-party notices and attribution, see [Notices](source/NOTICE.md), [Licence](source/LICENSE) and [Credits](source/CREDITS.md).

## Thanks

Thanks to **Dirol** (dishisolo), **BlizzardNight** and **Chip** for awesome feedback, suggestions and bug reports.

Thanks to **[ID-Gamer](https://github.com/ID-Gamer)** for the third-person gamepad camera work behind the new Gamepad play styles.

## Changelog

### 0.9.99

[Release notes and downloads](https://github.com/bldbrne-vr/bldbrne-vr/releases/tag/v0.9.99)

- **The Hunter's Watch**: health, stamina, Blood Vials and bullets on your left wrist. Every pair of gloves has its own watch.
- **Awaken the Holy Moonlight Sword**: hold it in both hands and pull the left trigger. The fifth hit bursts.
- **The Flamesprayer** sprays real fire that lights up the street.
- **Aim guns your way**: point the barrel where your controller points, and tilt it until it feels natural.
- **Better two-handed grip**, new moves for the Burial Blade, the Beasthunter Saif and the Amygdalan Arm, and a Beast Claw that breathes.
- **Co-op**: hosts no longer get stuck on a loading screen when a friend leaves, so please update together.

### 0.9.98

[Release notes and downloads](https://github.com/bldbrne-vr/bldbrne-vr/releases/tag/v0.9.98)

- **Cut many more enemies apart**: dogs, crows, rats, beasts and even giants can lose a head, leg, tail or wing, and the wounds look better.
- **Mouse and keyboard on your monitor**: works in third person and first person. Press **Tab** to switch between them.
- **No more rainbow blood** on enemies and clothes in VR.
- **Radeon cards**: Simplified Rendering should no longer crash on the RX 6000 series and older. FSR 4.1.2 is updated for supported cards and still experimental.
- **Two graphics cards in your PC?** The launcher and Perf Scan now use the one your headset runs on.
- **Big weapons feel a bit quicker**, and more fixes in VR, on the flat screen and in the launcher.

### 0.9.97

[Release notes and downloads](https://github.com/bldbrne-vr/bldbrne-vr/releases/tag/v0.9.97)

- **Co-op for four**: bring up to three friends. Enemies and bosses get tougher with every hunter who joins. Everyone in the party needs 0.9.97.
- **First person on your monitor**: no headset needed. Pick *Flat / First Person / Gamepad* on the Play page.
- **A lot more frames**: more than twice as many on the flat screen, and more in VR too.
- **Simplified Rendering at your headset's full rate**: 90 FPS at 90 Hz instead of 45.
- **Better Perf Scan**: it always suggests DLSS or FSR at Quality, sized to fit your PC.
- **Lean dodges are more reliable**, Blood Vials work with split blades in both hands, a crash when arriving in a new area is fixed, and more fixes.

### 0.9.9

[Release notes and downloads](https://github.com/bldbrne-vr/bldbrne-vr/releases/tag/v0.9.9)

- **Arcade mode**: untick *Soulslike Experience* in the launcher for an easier hunt made for VR. In co-op, the host decides.
- **New moves**: dash with the Burial Blade, leap with the Beast Claw, impale with the Saw Spear and spin the Threaded Cane overhead.
- **Dodges follow you**: quicksteps bend toward your stick, and leaning back is easier.
- **More limbs come off**, viscerals reach further, and a raised torch thins the fog around you.
- **Safer saves**, steadier co-op, a likely cause of cutscene crashes fixed, and more fixes.

### 0.9.88

[Release notes and downloads](https://github.com/bldbrne-vr/bldbrne-vr/releases/tag/v0.9.88)

- **Co-op connects for more people**: more ways through home routers, and a quiet encrypted backup connection when a direct link is not possible.
- **No fog walls between areas with friends**, a downed partner stays where they fell, and you can see what they hold.
- **Dodging reads your body better**: natural leans and ducks are picked up more easily.
- **Throws go where your hand pointed**, and spamming weak hits pays less.
- **Smooth stick turning (experimental)**, a Clear shader cache button in the launcher, and fixes.

### 0.9.86

[Release notes and downloads](https://github.com/bldbrne-vr/bldbrne-vr/releases/tag/v0.9.86)

- **Co-op over the internet should connect now**: both games knock through home routers, so friends on different networks can find each other.
- **The Beckoning Bell rings anywhere, for free**: no Insight, and it works where you've already beaten the boss.
- **Flat screen got the fog**, and no more crash at start with DLSS on.
- **Big weapons part the fog wider**, and the distant mist no longer shimmers.
- **Whips feel snappier**, safer soft saves, a fresh launcher, and fixes.

### 0.9.82

[Release notes and downloads](https://github.com/bldbrne-vr/bldbrne-vr/releases/tag/v0.9.82)

- **Simon's Bowblade: over-draw and volley**: stretch past full draw and hold for an arrow that goes through enemies; shoot it at the sky and arrows rain down in front of you.
- **Block bullets, or swat them** with your blade, and Rifle Spear impales hold their enemy in place.
- **Uses less memory**: about 1 GB less at high resolutions.
- **Crashes leave a trace**: the game writes a crash note almost every time.
- **Better gamepad play**, no soft saves in boss fights, steadier weapon switching, and fixes.
- **New licence for this project's own work**: GPTL 1.0 (<https://gptl.ai>), starting with the source published for this version.

### 0.9.79

[Release notes and downloads](https://github.com/bldbrne-vr/bldbrne-vr/releases/tag/v0.9.79)

- **Antivirus false alarm fixed**: the small Bldbrne-VR.exe starter in the install folder no longer carries a spare copy of the launcher's pictures, which made antivirus programs flag it. Updating replaces it.
- Everything else is the same as 0.9.78.

### 0.9.78

[Release notes and downloads](https://github.com/bldbrne-vr/bldbrne-vr/releases/tag/v0.9.78)

- **Hit a lever to work it**: smack or shoot a Chalice Dungeon lever and it moves.
- **Lock-on follow** (off by default): your view keeps the locked target in front of you.
- **Honed steel that really shines**: the Blades of Mercy and the Rakuyo polish their own steel.
- **Foveation changes on the fly**, and no more black corners at the edges of your view.
- **Quicker ladders and earlier status warnings**, plus memory savings and fixes.

### 0.9.77

[Release notes and downloads](https://github.com/bldbrne-vr/bldbrne-vr/releases/tag/v0.9.77)

- **No hat in your face**: every hat and helmet is hidden in first person, drapes too.
- **Cleaner sound**: no more crackles and pops when the sound ran dry.
- **Blacksky Eye aim mark**: a faint mark shows where its meteor will land.
- **Heavier Tonitrus, easier grabs**: levers, the two-handed grip and fan cards are more forgiving.
- **Lingering fog and quicker ladders**, plus memory savings and fixes.

### 0.9.76

[Release notes and downloads](https://github.com/bldbrne-vr/bldbrne-vr/releases/tag/v0.9.76)

- **Left-handed on the Play page**: one tick next to Play style puts your weapon in your left hand.
- **Clearer settings**: "Game default" now says what it means, like "Game default (Off)".
- **Fewer floating orbs**: the glowing balls over the Corpse Pile's heaps and in the Research Hall's archway are gone.

### 0.9.75

[Release notes and downloads](https://github.com/bldbrne-vr/bldbrne-vr/releases/tag/v0.9.75)

- **Your weapons talk**: the first time you take up a trick weapon, a Yharnam voice tells you how to use it in VR.
- **Left-handed play**: one switch mirrors the whole world, so your main weapon is in your left hand.
- **Dynamic resolution**: heavy scenes drop a little sharpness instead of frames, then climb back.
- **Far fewer first-time stutters**: shaders for your settings are prepared at startup, now covering Yahar'gul, Cainhurst, the Nightmares and The Old Hunters.
- **Also**: hits buzz a little harder when they land, choose how many free vials you get, Tonitrus crackles blue-white, better throws and Bowblade arrows, an easier Chikage scabbard, and a batch of fixes.

### 0.9.7

[Release notes and downloads](https://github.com/bldbrne-vr/bldbrne-vr/releases/tag/v0.9.7)

- **The Chikage's scabbard is real**: slide the blade into it at your hip or in your left hand to coat it in blood, then snap it out for a quick draw that dashes forward and cuts hard.
- **Change graphics while you play**: lamp shadows, lighting, moon glow and parallax switch in the VR menu without a restart.
- **The Bloodletter is a real flail**: heavy in one hand, your left hand can take its hilt, and you can smash its blood explosion down yourself. You feel the blood pulse as it builds, and the blast hits like a hammer.
- **Smoother SteamVR**: your weapon hitches far less in your hand, most of all on a Quest through Link.
- **Fog you can fight through**: shots cut a lane through it and explosions blow it away.
- **Also**: sharper lamp shadows (Low, Medium, High), quicker lean and duck dodges, whips that cost stamina per lash, mods in the launcher, and a batch of fixes.

### 0.9.68

[Release notes and downloads](https://github.com/bldbrne-vr/bldbrne-vr/releases/tag/v0.9.68)

- **Tilting your head no longer splits the picture**: the camera now rolls with your head, so near things (hands, weapon) no longer sit at different heights in the two eyes. That could feel cross-eyed or queasy. `camera_roll=0` in vr.ini goes back.
- **Foveated upscaling covers the view more evenly up and down** on headsets that see farther down than up (Quest 3).

### 0.9.65

[Release notes and downloads](https://github.com/bldbrne-vr/bldbrne-vr/releases/tag/v0.9.65)

- **Laurence no longer crashes the game**: walking into his fight could close the game or leave the room gray.
- **No more stray glow orbs**: cold blue balls of light with no lamp behind them are gone; candles, lanterns and fires keep their glow.
- **Hunter tools no longer refuse with "no bullets" when you have them** (the game's own HUD with the health or stamina colours on).
- **Blood bullets by syringe** never take your health and then show a refusal.
- **Smoother start**: the shaders of the items in your hands are built before the first frame of the world.

### 0.9.61

[Release notes and downloads](https://github.com/bldbrne-vr/bldbrne-vr/releases/tag/v0.9.61)

- **The launcher's start-up file is replaced**: Windows Defender began to block it on 18 November in every version from 0.9.3 to 0.9.6. It is the packaging tool's own stub, unchanged since 0.9.3; this version ships it as a new file that Defender passes.
- If Windows removed the file and the launcher no longer starts, install again from the new installer. Nothing else changes: the game is 0.9.6's.

### 0.9.6

[Release notes and downloads](https://github.com/bldbrne-vr/bldbrne-vr/releases/tag/v0.9.6)

- **New graphics**: lanterns, torches and gunshots cast real shadows, fog hangs where it lies and is lit by lamps and the moon, with moonlight in the air, deeper shading, wet streets and reflecting water. The game turns on what your graphics card has room for; cards under 10 GB keep the game's own look.
- **A film look for everyone**: softer highlights, eyes that adjust to the dark, and cobbles and bricks with real depth.
- **Dismemberment**: the Beast Claw, the Burial Blade's scythe and a hard enough blow take limbs off.
- **Viscerals you can feel, cutscenes framed as the game shot them**, and a night that changes under the blood moon.
- **Faster**, sharper weapons, more reliable Meta Link starts, and many fixes.

### 0.9.5

[Release notes and downloads](https://github.com/bldbrne-vr/bldbrne-vr/releases/tag/v0.9.5)

- **The Kos Parasite, reborn**: with the Milkweed rune, lash its tentacles, spit poison and perform the ritual; without it, punch.
- **Weapons that answer your swing**: Tonitrus calls down lightning, the Moonlight Sword's wave hits what you swing at, split blades hone, the Amygdalan Arm slams, and the bow turns near misses into hits.
- **Weapon switches that land**: a press at your shoulder counts the moment you reach it, even mid-swing.
- **Smoother menus and a faster first start**: the game holds your headset's refresh rate, and shader preparation runs about twice as fast.
- **GPU Tweak III crash fixed**, easier chest grabs, smoother levers and doors, and more fixes.

### 0.9.4

[Release notes and downloads](https://github.com/bldbrne-vr/bldbrne-vr/releases/tag/v0.9.4)

- **Play with a gamepad**: a new Play style, first or third person; your motion settings come back when you switch back.
- **The Beast Cutter swings like a heavy chain**: its reach follows your swing, and it no longer folds into your hand.
- **Hear the full charge**: the game's own charge sound when a charged attack is ready.
- **Knock on doors in VR** and **lean out of the way a little easier**.
- **More frames, fewer hitches**: about 3% faster native stereo, no freeze on arrival, fewer stutters in The Old Hunters, and fixes.

### 0.9.32

[Release notes and downloads](https://github.com/bldbrne-vr/bldbrne-vr/releases/tag/v0.9.32)

- **VR menus hold steady on Virtual Desktop**: the settings and lamp menus no longer sway the world with your head.
- **The Brain of Mensis lever works**: it uses the game's own prompt again.
- **The Amygdalan Arm snaps back cleaner**: small swings pull it straight back in, no more flailing.
- **Dodging explained** in the controls guide: lean, step aside or duck under a swing.

### 0.9.31

[Release notes and downloads](https://github.com/bldbrne-vr/bldbrne-vr/releases/tag/v0.9.31)

- **Ludwig's arena no longer crashes**: walking into the Ludwig fight could close the game.

### 0.9.3

[Release notes and downloads](https://github.com/bldbrne-vr/bldbrne-vr/releases/tag/v0.9.3)

- **The Amygdalan Arm, alive**: in whip form it lashes out to 3.5 m, grabs and hurls whatever it hits, and stabs straight ahead from a still hand.
- **Stake Driver, kicked shut**: the charged blast slams the stake back into its normal form, with a second jolt in your hand as it locks.
- **No more slowdown in long sessions**: the frame rate holds after hours and many areas.
- **Foveated upscaling on by default**: DLSS or FSR on the middle of each eye, more frames everywhere else.
- **Doors, chests and lamps in VR, and a Doll respec**: open and light them without leaving your eyes, move your stat points for free at the Doll, ladder skip on by default, a new launcher, and fixes.

Older versions: see the [releases](https://github.com/bldbrne-vr/bldbrne-vr/releases).
