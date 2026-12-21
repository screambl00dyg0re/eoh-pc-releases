<div align="center">

# JoJo's Bizarre Adventure: Eyes of Heaven PC port

An unofficial, free fan port of the PS4 game to Windows. It runs the original game code natively on your PC, at 60 FPS, with modern anti-aliasing and upscaling.

## ONLINE MULTIPLAYER IS HERE!

**Beta 5 adds online play with rollback netcode**: Singles and Doubles (up to 4 players), at 30 or 60 FPS, with you and your buds, invites and a relay server for strict routers. It's open for testing right now, so grab the newest release, start **Play online.bat** and go beat someone up. Any and all feedback is more than welcome, please let me know how it goes for you. 
**Most importantly: have fun!**

[**Download the latest beta**](../../releases) · [Report a bug](../../issues/new/choose) · [Changelog](../../releases)

</div>

> [!IMPORTANT]
> **No game files are included, and none ever will be.** You need your own dump of your own copy of the European PS4 release, **CUSA04909, version 01.00** (base game, no update). Please don't ask for the game or share it here.

## What this is

Eyes of Heaven never came to PC. This project takes the PS4 version and runs its code directly on your processor (the PS4 uses the same kind of CPU as a PC), with a custom layer standing in for the PS4's system software and the graphics translated to Vulkan. Standalone program built around your own copy of the game, no emulation!

It started from [SpartanPort](https://github.com/FelipePrado0/gow3_pc), the native God of War III port, and uses graphics code from [shadPS4](https://github.com/shadps4-emu/shadPS4).

## Features

**Frame rate**
- 60 FPS, with the game's timing fixed to match: fight speed, the match timer, voice lines, Dual Heat Attacks, Dual Combos, stage intros, story cutscenes and menus all play at their original pace.
- The original 30 FPS is still there if you want it.
- Optional "Fast menus" for quicker menu animations.

**Graphics**
- Anti-aliasing and upscaling: NVIDIA DLSS (RTX cards), AMD FSR 4, FSR 3.1, SMAA or FXAA.
- Render at 1080p (original), 1440p or 4K.
- Up to 16x texture filtering.

**Fixes**
- The voice-line dropouts the game has under emulation are fixed.
- Two start-up freezes (black screen, endless loading icon) are fixed.

**Online multiplayer (beta)**
- Rollback netcode, at 30 or 60 FPS (a room with a 30 FPS player plays at 30 for everyone).
- Singles and Doubles with up to 4 players: Host Match, Quick Match, Custom Match.
- Friends list and invites.
- A relay server for players whose routers won't connect to each other, used automatically.
- Plain on-screen messages when something goes wrong, saying what to do.

**Launcher**
- Checks your game folder and tells you in plain words if it's the wrong region or version.
- Undoes the DLC-loader patch found in some dumps, without touching your files.
- Picks a recommended anti-aliasing setting for your graphics card.
- "Report a problem" saves your logs and PC details as one zip (your Windows user name is removed).
- Tells you when a new version is out.

## Before you start: the game files you need

The port runs your own copy of the European PS4 release, **CUSA04909, version 01.00**. You need the whole extracted game folder, and these have to be in it:

```
CUSA04909\                 <- choose this folder
   eboot.bin               <- the game program
   sce_module\             <- must have libc.prx and libSceFios2.prx in it
   sce_sys\                <- must have param.sfo in it
   data\ ...               <- the rest of the game's files
```

- If `sce_module` or `sce_sys` is missing, the game will not start. They are part of the game, so nothing from the PS4's own system software is needed.
- A `.pkg` file by itself will not work. The port needs the extracted folder.

## Getting started

1. Download `EyesOfHeaven-PC-<version>.zip` from [Releases](../../releases).
2. Extract the whole folder somewhere normal, like `C:\Games\EyesOfHeaven`.
3. Open `Eyes of Heaven.exe` and choose your game folder (the one with `eboot.bin` in it). If Windows says "Windows protected your PC", click **More info**, then **Run anyway** (the program isn't digitally signed).

To update, extract the new zip over the old folder. Your saves and settings in the `user` folder stay.

The first start and the first match load slower than later ones while shaders are prepared.

**Needs:** Windows 10 or 11 (64-bit), a graphics card with Vulkan support, and a controller (keyboard works too).

## Status

This is a beta. Story Mode, Free Battle and the menus are playable with a controller, but it has only been tested on a few PCs so far, mostly NVIDIA.

Coming up next:
- Xbox button icons when you play on an Xbox controller
- A mods folder for costume and color mods
- Online settings in the launcher (for now, use Play online.bat)
- Smoother story cutscenes at 60 FPS

Known issues are listed with each [release](../../releases).

## Reporting a bug

In the launcher, click **Report a problem**. It saves a zip on your Desktop. Then [open a bug report](../../issues/new/choose), attach the zip, and say what happened and how to make it happen again. A screenshot or short clip helps a lot for anything visual.

Not worth reporting yet: other regions or versions being refused, and the Windows "unsigned program" warning. Those are known. Online problems ARE worth reporting: click Report a problem before you start the game again.

## FAQ

**Does this project utilize AI?** Yes. I am using an AI agent to assist me in my work on this. I am not technologically inept, but I am admittedly poor at writing code. I apologize if this crosses a line for you, but I really don't want to debate anyone on this topic. I ask if you do not condone AI usage, that you please close this webpage and move on. 

**Is this an emulator?** No. The game's own code runs natively; only the PS4's system libraries and graphics are replaced.

**Can I use the Japanese or US version?** Not yet. Only the European release (CUSA04909, 01.00) is supported for now.

**Does online work?** Yes! Since beta 5. Start **Play online.bat** instead of Eyes of Heaven.exe, pick a name, then Online battle > Player Match in the game. It's a beta, so please report anything that goes wrong.

**AMD or Intel graphics?** They should work through Vulkan, but they're barely tested. Reports are very welcome.

**Will it cost anything?** No. It's free, there are no donations, and it never will be sold.

**Why hasn't X been patched yet?** Unfortunately, I can only do so much at once. There is one human and one AI agent working on this. I have been doing all the playtesting and troubleshooting myself, and depending on what I'm working on, it can be quite time consuming. Please give me some patience, and I apologize for any inconvenience. 

## Credits

- [Felipe Prado](https://github.com/FelipePrado0/gow3_pc) for SpartanPort, the God of War III port this builds on
- deadinside28 ([bloodborne_pc](https://github.com/deadinside28/bloodborne_pc)) and Supermedo ([bloodborne_pc for Windows](https://github.com/Supermedo/bloodborne_pc)), whose native ports SpartanPort comes from
- The [shadPS4](https://github.com/shadps4-emu/shadPS4) team for the video core, and cuesta4 for the [shadPS4 fork](https://github.com/cuesta4/shadPS4/tree/eltutz) with its rendering fixes
- Open-source libraries: SDL3, FFmpeg, Dear ImGui, LibAtrac9, sirit, xbyak, Vulkan Memory Allocator, FSR, SMAA and others (full list in each release's source zip)

## Legal

Not affiliated with or endorsed by Bandai Namco, CyberConnect2, Sony or Shueisha. JoJo's Bizarre Adventure belongs to its owners. This port contains no game data.

The port's code is free software under the GNU GPL v2 or later. Each release has its source code attached.
