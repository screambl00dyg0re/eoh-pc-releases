<div align="center">

<img src="pictures/banner.jpg" alt="JoJo's Bizarre Adventure: Eyes of Heaven, unofficial PC port" width="100%">

# JoJo's Bizarre Adventure: Eyes of Heaven PC port

**Eyes of Heaven never came to PC. Now it runs on one: natively, at 60 FPS, with rollback online play.**

[![Latest beta](https://img.shields.io/github/v/release/screambl00dyg0re/eoh-pc-releases?include_prereleases&label=latest%20beta&color=c2187a&style=for-the-badge)](../../releases) [![Downloads](https://img.shields.io/github/downloads/screambl00dyg0re/eoh-pc-releases/total?color=3c237a&style=for-the-badge)](../../releases) [![Windows 10 and 11](https://img.shields.io/badge/Windows-10%20%7C%2011-3c7ab2?style=for-the-badge)](#what-your-pc-needs) [![Free, GPL](https://img.shields.io/badge/free-GPL-378000?style=for-the-badge)](LICENSE)

### [Download the latest beta](../../releases)

[The files you need](#the-game-files-you-need) · [Getting started](#getting-started) · [Play online](#play-online) · [Features](#features) · [FAQ](#faq) · [Report a bug](../../issues/new/choose)

</div>

> [!IMPORTANT]
> **No game files are included.** You need your own dump of your own copy of the European PS4 game, **CUSA04909, version 01.00** (no update). Please don't ask for the game or share it here.

<table>
  <tr>
    <td width="50%"><img src="pictures/dio-the-world.jpg" alt="DIO and The World in front of a green moon"></td>
    <td width="50%"><img src="pictures/crazy-diamond-rush.jpg" alt="Josuke and Crazy Diamond landing a rush of punches"></td>
  </tr>
  <tr>
    <td><img src="pictures/polnareff.jpg" alt="Polnareff and Silver Chariot"></td>
    <td><img src="pictures/dio-diavolo.jpg" alt="DIO and Diavolo in a Dual Heat Attack"></td>
  </tr>
</table>

<details>
<summary><b>More screenshots</b></summary>
<br>
<table>
  <tr>
    <td width="50%"><img src="pictures/diavolo.jpg" alt="Diavolo with his hair flying"></td>
    <td width="50%"><img src="pictures/josuke.jpg" alt="Josuke and Crazy Diamond"></td>
  </tr>
  <tr>
    <td><img src="pictures/dio-hand.jpg" alt="DIO reaching out"></td>
    <td><img src="pictures/iggy.jpg" alt="Iggy and The Fool"></td>
  </tr>
  <tr>
    <td><img src="pictures/king-crimson.jpg" alt="Diavolo and King Crimson"></td>
    <td><img src="pictures/star-platinum.jpg" alt="Star Platinum in the middle of a rush"></td>
  </tr>
  <tr>
    <td><img src="pictures/jotaro.jpg" alt="Jotaro at the airport in Story Mode"></td>
    <td><img src="pictures/character-select.jpg" alt="The character select screen"></td>
  </tr>
</table>
</details>

## ONLINE MULTIPLAYER IS HERE!

Singles and Doubles, up to 4 players, with **rollback netcode** at 30 or 60 FPS. Bring your buds, or go beat up a stranger. It's a beta and it's open for testing right now, so any and all feedback is more than welcome. Please let me know how it goes for you.

**Most importantly: have fun!**

## The game files you need

This is the confusing part, so here it is up front. You need the **whole extracted game folder**, and these four have to be in it:

<img src="pictures/game-files.png" alt="Your game folder needs eboot.bin, data, sce_sys and sce_module. A .pkg file, the Japanese or US version, an updated game, or only some of the files won't work." width="100%">

If `eboot.bin`, `sce_sys` or `sce_module` is missing, the launcher tells you. You don't need anything from the PS4's own system software.

## Getting started

1. Download `EyesOfHeaven-PC-<version>.zip` from [Releases](../../releases) and extract the whole folder somewhere normal, like `C:\Games\EyesOfHeaven`.
2. Open **`Eyes of Heaven.exe`**. If Windows says "Windows protected your PC", click **More info**, then **Run anyway** (the program isn't digitally signed).
3. Choose your game folder, the one with `eboot.bin` in it. The launcher checks it for you.
4. Pick your edge smoothing (the best one for your graphics card is suggested), then click **Play**. That's it.

The first start and the first fight load slower than later ones. That's normal.

**Updating:** extract the new zip over the old folder. Your saves and settings are in the `user` folder, so keep that one.

## Play online

1. Start **`Play online.bat`** instead of `Eyes of Heaven.exe`. The first time, it asks for the name other players will see. Then click **Play**.
2. In the game: **Online battle > Player Match**, then **Singles** or **Doubles**.
3. **Host Match** makes a room. **Quick Match** and **Custom Match** join one.

- **Get everyone on the newest version.** If you can't see each other's rooms, check that first.
- **Friends:** press **Insert** (or R3 + L2 on a controller), then **Game > Friends**. To play with one, make a room and use **Invite a Friend**.
- **30 or 60 FPS:** if one player is on 30, the whole room plays at 30, so nobody gets an edge. Don't want that? Turn on **60 FPS players only**.
- **Strict router?** If you two can't connect directly, the match goes through a relay server by itself. Nothing to set up.

## Features

| Feature | What you get |
|---|---|
| **60 FPS** | With the game's timing fixed to match: fights, the match timer, voice lines, Dual Heat Attacks, cutscenes and menus play at their original pace. The original 30 is still there if you want it. |
| **Graphics** | 1080p, 1440p or 4K. NVIDIA DLSS, AMD FSR 4 and FSR 3.1, SMAA or FXAA. Up to 16x texture filtering. |
| **Online** | Rollback netcode, Singles and Doubles, friends, invites, and a relay for strict routers. |
| **A menu in the game** | Graphics, button mapping, sound, trophies, cheats and more, in ten languages. Press Insert, or R3 + L2. |
| **Mods** | Drop `.cpk` mods in the `mods` folder. Your game folder is never changed. |
| **Cheats** | Gold, unlock everything, full HH gauge and more. Fight cheats switch off online. |
| **Steam and Discord** | **Add to Steam** in the launcher puts the game in your library with its cover pictures. Discord can show who you're fighting as. |
| **Fixes** | The voice lines that cut out under emulation play properly, and two start-up freezes are gone. |

## What your PC needs

- Windows 10 (1903 or newer) or Windows 11, 64-bit
- A graphics card with Vulkan 1.3 and an up-to-date driver. NVIDIA GTX 900, AMD RX 400, Intel Arc or newer is a sensible minimum, but I can't test every card
- A 64-bit processor with AVX (Intel 2011 or newer, AMD FX or newer)
- A controller is best. Keyboard works too

## Where it's at

This is a beta. Story Mode, Free Battle, online and the menus are playable, but it's only been tested on a few PCs so far, mostly NVIDIA. One AMD laptop crashed on start-up, so reports from AMD players help a lot.

Coming up next: online play right from the launcher, more online testing with real people, Xbox button icons, and smoother story cutscenes at 60 FPS. After online is solid, I want couch co-op in there.

Known issues are listed with each [release](../../releases).

## Reporting a bug

Click **Report a problem** in the launcher **before you start the game again** (starting it again can replace the logs). It saves a zip on your Desktop with the game's logs and your PC details. Your Windows user name is removed, and no game files or passwords are in it. Then [open a bug report](../../issues/new/choose), attach the zip and tell me what happened. A screenshot or short clip helps a lot for anything visual.

Online problems are very much worth reporting. Say if you were on Wi-Fi or a cable, and roughly where you are.

Want to help out? [Here's what I need tested the most.](CONTRIBUTING.md)

Not worth reporting yet: other regions or versions being refused, and the Windows "unsigned program" warning. Those are known.

## FAQ

**Does this project utilize AI?** Yes. I am using an AI agent to assist me in my work on this. I am not technologically inept, but I am admittedly poor at writing code. I apologize if this crosses a line for you, but I really don't want to debate anyone on this topic. I ask if you do not condone AI usage, that you please close this webpage and move on.

**Is this an emulator?** No. The PS4 uses the same kind of processor as a PC, so the game's own code runs directly on yours. Only the PS4's system software and graphics are replaced.

**Can I use the Japanese or US version?** Not yet. Only the European release (CUSA04909, 01.00) works for now.

**Does online work?** Yes, since beta 5. Start **Play online.bat**, then see [Play online](#play-online). It's a beta, so please report anything that goes wrong.

**AMD or Intel graphics?** They should work, but they're barely tested. Reports are very welcome.

**Will it cost anything?** No. It's free, there are no donations, and it never will be sold.

**Why hasn't X been patched yet?** Unfortunately, I can only do so much at once. There is one human and one AI agent working on this. I have been doing all the playtesting and troubleshooting myself, and depending on what I'm working on, it can be quite time consuming. Please give me some patience, and I apologize for any inconvenience.

## Credits

- [Felipe Prado](https://github.com/FelipePrado0/gow3_pc) for SpartanPort, the God of War III port this builds on
- deadinside28 ([bloodborne_pc](https://github.com/deadinside28/bloodborne_pc)) and Supermedo ([bloodborne_pc for Windows](https://github.com/Supermedo/bloodborne_pc)), whose native ports SpartanPort comes from
- The [shadPS4](https://github.com/shadps4-emu/shadPS4) team for the video core and the online server, and cuesta4 for the [shadPS4 fork](https://github.com/cuesta4/shadPS4/tree/eltutz) with its rendering fixes
- SutandoTsukai181, whose PS3 60 FPS patch showed the way for the 60 FPS mode
- Open-source libraries: SDL3, FFmpeg, Dear ImGui, LibAtrac9, vgmstream, sirit, xbyak, Vulkan Memory Allocator, FSR, SMAA and others (full list in each release's source zip)

## Legal

A free fan project. Not affiliated with or endorsed by Bandai Namco, CyberConnect2, Sony or Shueisha. JoJo's Bizarre Adventure: Eyes of Heaven, its characters and its logo belong to their owners: © Hirohiko Araki / SHUEISHA, © LUCKY LAND COMMUNICATIONS / SHUEISHA, JoJo's Animation Project, © BANDAI NAMCO Entertainment Inc. No game files are in this port or on this page.

The port's code is free software under the GNU GPL v2 or later. Each release has its source code attached.
