<!--
SPDX-FileCopyrightText: 2026 shadPS4 Emulator Project
SPDX-FileCopyrightText: 2026 BB-VR contributors
SPDX-License-Identifier: GPL-2.0-or-later
-->

# Night of the Hunt VR

An unofficial, independent VR mod for Bloodborne. No game files are included.

## Download

- [Portable (zip)](https://github.com/bldbrne-vr/bldbrne-vr/releases/latest/download/Bldbrne-VR-win-Portable.zip) (recommended)
- [Installer (Windows)](https://github.com/bldbrne-vr/bldbrne-vr/releases/latest/download/Bldbrne-VR-win-Setup.exe)

Already on 0.2.6 or earlier? Let the launcher update, then choose **Install the new version** on the Play page once. Your settings and saves come with you.

## Supported game version

Bloodborne for PS4, version 1.09. Tested with CUSA03173 and CUSA00900.

## How to use

1. Install the mod and open **Bldbrne-VR** from the Start menu. For the portable version, extract the whole ZIP and open `Bldbrne-VR.exe` at the top level.
2. Connect your headset and start your VR software.
3. Choose your **Game folder** — the Bloodborne 1.09 folder containing `eboot.bin`.
4. **Have an existing save from shadPS4?** Choose its home folder under **Saves folder (optional)**. Otherwise, skip this step: your saves stay with the mod.
5. Launch the game, put on your headset, and enjoy the hunt!

**No separate shadPS4 is needed.** The mod ships its own VR build of shadPS4 and always uses it; it is updated together with the launcher.

The first launch may stutter while shaders are built. Existing saves are used in place; use **Save backups** in the launcher to back them up before playing.

## Linux

Night of the Hunt VR also runs natively on x86-64 Linux, with any OpenXR runtime (SteamVR, Monado). There is no Windows compatibility layer in between. Start your VR software, open the launcher, choose your game folder and launch.

[Running and building on Linux](launcher/linux/README.md) lists the requirements, the build commands and the packaging.

## Controls

These are the default **Motion** controls with **Move with: Left stick**, using Touch-style button names (X/Y left, A/B right). For your headset's bindings, choose **Show VR controls** on the in-game VR page, or open the launcher's **Controls** page: a tab for each controller with its own button names, and a searchable **VR interactions** guide.

### LEFT CONTROLLER

- **Move:** push the stick. **Run:** click it while moving; centre it to stop running.
- **Jump:** while running forward, press **A** on the right controller or click the left stick again. Steering away from your run direction makes A dodge instead.
- **Shoot / parry:** aim your gun and press the trigger.
- **Quick items:** squeeze the grip (or press **X**) to open the item fan, then squeeze the grip again on an item to take it and hold it; the trigger uses it. With body slots enabled, grip at a pocket to take its item.
- **Heal:** squeeze the grip at the vial pouch on your left hip, or reach over your right shoulder and squeeze, then stab the vial into your wrist or body. It works mid-fight too. With **X button: Vial**, X readies a vial instead; with **Blood Vial: Button**, X heals directly.
- **Y:** tap to open the item fan. On SteamVR's menu layout, Y opens the game menu instead; hold it to recenter.
- **Menu:** open the game menu; hold to recenter. On SteamVR, this button opens the dashboard instead.

### RIGHT CONTROLLER

- **Attack:** swing your weapon. **Heavy attack:** hold the trigger to charge, then swing.
- **Grip:** transform or prepare a physical weapon action; see the examples below.
- **Turn:** move the stick left/right. **Target / lock on:** click the stick.
- **Next quick item:** flick the stick down. **Blood bullets:** hold it up.
- **Dodge:** press **A**, steering with the movement stick. While running forward, A jumps.
- **Interact:** press **B** to talk, open doors or pick up items.
- **Roll:** while moving, press **A+B together**, or **B then A in quick succession**, to roll in the movement-stick direction. While locked on, this becomes a quickstep.

### Physical actions

- **Soft dodge:** lean, step or duck to move the hunter out of a blow. This physical evasion does not play a roll animation; the separate lean-to-roll option is off by default.
- **Switch at the shoulder:** with **Shoulder weapon switch** enabled, tap **B at your right shoulder** or **Y at your left shoulder**. Hold there for about **0.4 seconds** to go unarmed; tap again to draw your weapon back.
- **Two-hand a weapon:** squeeze the right grip to free your left hand, bring the left hand to the handle, then squeeze the left grip. Release **both grips** to let go. The Whirligig Saw skips the initial right-grip squeeze.
- **Split Blade of Mercy / Rakuyo:** squeeze the right grip, grip the hilt with your left hand, then pull apart. To rejoin, bring the blades together side by side and squeeze the left grip again.
- **Physical gestures:** near the Doll, bow, point/wave, or raise a hand for rally/approval. Make Contact is also recognised; see the guide below for its pose and encounter. The corresponding gesture must be learned. Hold **Y**, then press **B** for the normal gesture menu.
- **Levers:** with **Physical levers** enabled, grip and pull with either hand.
- **Bare hands:** unarmed, your fingers follow yours. Touch a dead enemy to push it; squeeze the grip on it to grab, lift or drag it.

[Full controls and weapon guide](https://github.com/bldbrne-vr/bldbrne-vr/blob/main/CONTROLS.md) — weapon-specific transformations, bow use, paired blades, gestures and alternate controls.

**Using different controls?** Hold both stick clicks for one second to switch Motion / Buttons. **Move with: Right stick** swaps sticks, stick clicks and face-button actions; triggers, grips and weapon hands stay in place.

## Options

The sections below explain the supported launcher options. Expand only the category you need. Choose **Save settings**, or launch to apply changes. Many options also appear in game; **Scenes on a screen** and **Camera** are launcher-only.

Defaults below are for a fresh configuration of this version; existing saved settings take precedence. Advanced `vr.ini` tuning is outside this quick guide.

<details>
<summary>General</summary>

| Option | Default | What it does |
| --- | --- | --- |
| **Height** | As the hunter | As the hunter: his eye height. As the player: your real height (from the headset's floor). |
| **Adjust height** | 0 cm | Taller or shorter, from the choice above. Also corrects a floor that is a few cm off. |
| **Move with** | Left stick | Choose the movement stick. Also swaps stick clicks and face-button actions; weapon hands stay the same. |
| **Turning** | Snap 30° | Turn in fixed steps (snap) or continuously (smooth). |
| **Vibration** | 7 / 10 | Strength of every vibration. 0 turns it off. |

</details>

<details>
<summary>Controls</summary>

| Option | Default | What it does |
| --- | --- | --- |
| **Control style** | Motion | Motion: swing to attack. Buttons: the classic layout. |
| **Blood Vial** | Stab to inject | Stab the vial into your wrist, or use a button. |
| **X button** | Fan menu | Fan menu: X opens and closes your quick items. Vial: X readies a Blood Vial to stab. |
| **Gun laser** | Off | A thin line from the gun's barrel. |
| **Grip adjust** | On | Stand still and hold A+B for about 1.2 seconds. Align your controller with the frozen weapon, then release to save the grip. |
| **Stance** | Standing | Seated: smaller swings and throws, the lap counts for the vial. |

</details>

<details>
<summary>Comfort</summary>

| Option | Default | What it does |
| --- | --- | --- |
| **Body near your eyes** | Fade | Full body only: fade his coat where it comes close to your eyes. |
| **Hunter's body** | Full | See the hunter's whole body, only his hands and forearms, or only his hands. |
| **World size (eye distance)** | Standard (64 mm) | A smaller eye distance makes the world look larger. |
| **Scenes on a screen** | On | Show grabs, viscerals, doors and ladders on a virtual screen. |

</details>

<details>
<summary>HUD</summary>

| Option | Default | What it does |
| --- | --- | --- |
| **Health & stamina** | Wrist gauge | On your wrist, or in the corner like the game. |
| **Low-health warning** | On | A heartbeat in both hands and dark edges when your health is low. |
| **Echoes & Insight** | Look down | Look down: they show when you look down at your feet. |
| **Hit flash** | On | The edges of your view flash red when you are hit. |
| **HUD size** | Medium | The size of the health bars, items and prompts. |

</details>

<details>
<summary>Assists</summary>

| Option | Default | What it does |
| --- | --- | --- |
| **Extra health** | +10% | More maximum health for the hunter. |
| **Longer dodge invincibility** | Off | Extra invincibility after a quickstep or roll, in 1/30-second increments. Does not apply to backsteps. |
| **Instant ragdoll** | On | An enemy your blade kills goes limp at once. Off: its death animation. |
| **Ragdoll push** | Normal | How hard your swing throws the body. None: it just falls. |
| **Light attack stamina** | 80% | Light swing cost. Strong swings cost 100%; low stamina makes them light. |

</details>

<details>
<summary>Display</summary>

| Option | Default | What it does |
| --- | --- | --- |
| **Anti-aliasing** | SMAA | Game FXAA, dual-eye SMAA, or None. |
| **Distant detail** | Performance | Performance uses simpler distant models; Balanced adds detail; Quality keeps full models at a higher rendering cost. The in-game page indicates whether a change applies immediately or at the next start. |
| **Show enemy health bars** | Off | The bars over enemies you hit or lock on to. Boss bars always show. |
| **Camera** | First person | Choose the initial perspective. |

</details>

<details>
<summary>Body</summary>

| Option | Default | What it does |
| --- | --- | --- |
| **Tracked posture** | Lean | Lean keeps the spine's length as you move your head. |
| **Side lean limit** | 20° | How far the hunter leans sideways. More lean lets you move farther before he steps. |
| **Extra clipping protection** | Off | Protect sideways leans and restore the body in stages after a roll or hit. |
| **Posture smoothing** | 50 ms | Less smoothing follows faster; more softens small movements. |

</details>

<details>
<summary>Inventory</summary>

| Option | Default | What it does |
| --- | --- | --- |
| **Item access** | Menu | Choose the quick-item menu, body pouches, or both. Body pouches use the left grip; pocket/chest items follow equipped quick slots 1/2. |
| **Pouch touch feedback** | On | A small vibration when your hand finds a pouch. |

</details>

<details>
<summary>Feedback</summary>

| Option | Default | What it does |
| --- | --- | --- |
| **Low-health red edges** | On | A restrained red edge below 30% health. Takes priority over stamina color feedback. |
| **Health intensity** | 50% | Strength of the low-health red edge. |
| **Exhaustion desaturation** | On | Briefly soften colors at exhausted stamina, then fade back. Never full grayscale. |
| **Stamina intensity** | 50% | Strength of the brief exhaustion effect. |
| **Shoulder weapon switch** | On | B at right shoulder / Y at left: tap to switch, hold about 0.4 seconds for unarmed. Tap unarmed to restore the remembered weapon. |

</details>

<details>
<summary>Weapons</summary>

| Option | Default | What it does |
| --- | --- | --- |
| **Solid weapons** | Weapons only | Stop at walls and each other. Weapons only: just each other. |
| **Grip guide** | On | Hold the right grip to show where your left hand can grab. |
| **Swing feel** | 100% | Faint feedback during fast swings with both hands on one weapon. |
| **Wrist-flick reload** | On | After a shot, release the trigger. Snap the muzzle up or flick it down more sharply, then let it rebound slightly to reload. |
| **Blade sounds** | On | Your weapons ring when they meet; draw one along the other to sharpen it. |

</details>

<details>
<summary>Interactions</summary>

| Option | Default | What it does |
| --- | --- | --- |
| **Physical levers** | On | Grip a lever with either hand and pull. Off: original interaction. |
| **Lamp rest & travel** | On (experimental) | Rest, refill and travel between lit lamps. Offline only. Experimental. |
| **VR Grab attacks** | Off | Stay in VR during enemy grabs. The view follows the hunter. Off: existing behavior. |

</details>

<details>
<summary>Color</summary>

| Option | Default | What it does |
| --- | --- | --- |
| **Contrast** | 0% | Light and dark separation. 0 is unchanged. |
| **Saturation** | 0% | Color intensity. -100 is monochrome; 0 is unchanged. |
| **Gamma** | 0% | Midtone brightness. Higher is brighter; 0 is unchanged. |

</details>

<details>
<summary>Graphics</summary>

| Option | Default | What it does |
| --- | --- | --- |
| **Scaling** | 0% (headset resolution) | Changes resolution relative to what the headset requests. Higher values give a sharper image at a higher rendering cost. |
| **DLSS** | Off | NVIDIA RTX cards: renders smaller and reconstructs both eyes. Choose a profile (Balanced is the default) and use **SAVE AND RESTART**: the change applies from the next start. FSR 4 and FSR 3.1.5 are also available; DLSS 5 is not included. |

</details>

The in-game page also has **Show VR controls** and a read-only headset resolution display. Its **Smooth motion** option is inactive with the bundled launcher preset.

---

## Licence and copying

Night of the Hunt VR is free software, and it stays free.

- **shadPS4**, the emulator this project is built on, is licensed under the GNU General Public License v2.0 or later. Its files keep that licence.
- **Everything this project added** (the VR renderer, the VR gameplay, the launcher, the tools and the project's own assets) is offered under the **General Purpose Training License 1.0** (GPTL 1.0, <https://gptl.ai>): share it and build on it, and if you train a model on it and share or serve that model, release the model's weights, its training recipe and its credits as the licence says.
  - The **launcher, its scripts and the voice tools** are licensed under GPTL 1.0.
  - This project's files that are **compiled into the emulator** are licensed, at your option, under their GPL-family licence (GPL-2.0-or-later or AGPL-3.0-or-later, as each file's header says) or under GPTL 1.0. They stay available under the GPL family because the emulator is one program with shadPS4's code.
  - Files that hold work ported or adapted from other projects (named in [Credits](CREDITS.md)) are not offered under GPTL 1.0; they keep their GPL-family licence.
  - Every file states its licence in its header.
- A **compiled build** of the emulator is licensed under GPL-3.0-or-later, with the AGPL-3.0 terms applying to this project's AGPL files. [Notices](NOTICE.md) explains how the licences combine.
- Downloads up to and including 0.9.82 were published with the GPL and AGPL notices alone, and may be used under those terms. The GPTL offer starts with the source published for 0.9.82; later downloads carry it too.

### If you share it

You may copy, modify and share this project, in source or compiled form, **only** if you:

1. **Keep every copyright notice, licence text and credit**, in the source and in everything you distribute: installers, archives, mod packs, download pages.
2. **Credit Night of the Hunt VR by name and link to this repository** wherever you distribute it.
3. **Publish your complete corresponding source code** (every change and every file needed to build it) under the same licence, from the same place as your build.
4. **If you train a model on this project's own work and share or serve it**, release it as GPTL 1.0 sections 4 to 6 require.
5. **Mark your changes clearly**, and **do not present your version as this project** or use its name to promote yours.

### Violations

- Re-uploads without credit, builds without source, repacks with the notices stripped, and closed-source or paid versions of this work **are not forks. They are copyright infringement.**
- Under section 8 of the GPL-3.0 and AGPL-3.0, and section 8 of GPTL 1.0, **your licence ends automatically the moment you violate it.** From then on, every copy you distribute is unlicensed, compiled or not.
- We look for re-uploads on mod sites, stores, file hosts and video descriptions, and we **file DMCA takedown notices** with the hosts and platforms that carry infringing copies.
- Unsure whether your use is allowed? Open an issue and ask **before** you publish.

## Affiliation and rights

Night of the Hunt VR is an independent fan project. It is not affiliated with, endorsed, sponsored, or approved by Sony Interactive Entertainment, Sony Group Corporation, FromSoftware, or the shadPS4 project.

Bloodborne and PlayStation are trademarks of Sony Interactive Entertainment. Rights in Bloodborne and its game content remain with Sony and the respective rights holders. Other names and trademarks belong to their respective owners. No ownership of those rights is claimed by this project.

No game files are included. You must provide your own lawfully obtained copy of Bloodborne. Please do not request or share game files here.

For software licences, third-party notices and attribution, see [Notices](NOTICE.md), the licence texts in [LICENSES](LICENSES), [Licence](LICENSE) and [Credits](CREDITS.md).
