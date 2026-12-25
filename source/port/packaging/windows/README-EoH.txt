JoJo's Bizarre Adventure: Eyes of Heaven - unofficial PC port (beta)
====================================================================

FIRST: THE GAME FILES YOU NEED (they don't come with this download)
You need your own copy of the European PS4 game, CUSA04909, version 01.00 (no update), as an
extracted folder with these four in it:

  eboot.bin     the game itself
  data          characters, stages, sound (a folder)
  sce_sys       game information (a folder)
  sce_module    two small files the game needs (a folder)

A .pkg file won't work, it has to be the extracted folder. If one of the four is missing, the game
won't start, and the launcher tells you which one.

STARTING IT UP
1. Extract this whole folder somewhere normal, like C:\Games\EyesOfHeaven. Not from inside the zip.
2. Open "Eyes of Heaven.exe". If Windows says "Windows protected your PC", click More info, then
   Run anyway. (The program isn't digitally signed.)
3. Drop your game folder on the window. It checks everything and picks the best picture settings for
   your PC (Change lets you pick others).
4. Click Play. Have fun!

To play online, open the launcher again and click Online. It asks for a name the first time.

In the game, press F1 (or R3 + L2 on a controller) for the port's own menu: 60 FPS, graphics,
buttons, sound, friends, mods and more.

The first start takes a little longer, because it gets the graphics ready for your PC. That's normal.

WHAT YOUR PC NEEDS
- Windows 10 (1903 or newer) or Windows 11, 64-bit.
- A graphics card with Vulkan 1.3 and an up-to-date driver. NVIDIA GTX 900 / AMD RX 400 / Intel Arc
  or newer is a sensible minimum, but I can't test every card.
- A 64-bit processor with AVX (Intel 2011 or newer, AMD FX or newer).

Is the game slow? In the launcher, open Settings, click Change next to Picture and pick "Low-end PC":
30 FPS at 720p.

UPDATING
When there's a new version, the launcher says so on its first screen. Click it, then Update now. It
downloads the new version from GitHub, checks it and opens again. Your saves, settings and mods stay.
Coming from beta 5 or older, or doing it by hand: extract the new version over the old folder. Your
saves and settings are in the user folder, so keep that one.
Installed with RecompLauncher? Then that folder is called recompdata, and RecompLauncher does the
updates.
The launcher asks GitHub once per start if there's a newer version. It never downloads anything
unless you click Update now, and nothing about you is sent. To turn that off, add the line
update_check=0 under [launcher] in user\launcher.ini.
To play online, everyone in the match needs the newest version. Players on an older one can't see your
rooms, and you can't see theirs.

YOUR SAVES
The launcher backs up your save each time you press Play, if it changed. Something wrong with it? Open
Settings in the launcher, click Manage next to Saves, pick an older one and click Restore.
Played on shadPS4 before? In the same place, click From shadPS4 to carry on from that save. It's
copied, so shadPS4 keeps its own.

LANGUAGE
The launcher speaks English, Spanish, French and Italian. It uses the language you picked for the
game, or your Windows language if you haven't picked one.

STEAM
Close Steam, then click Add to Steam in the launcher's Settings. You get two entries: the normal
game, and one with Online at the end that goes straight into online play.

MODS
Put mod files (.cpk) in the mods folder. mods\README.txt explains the rest. Your game folder is
never changed.

SOMETHING WENT WRONG?
Click Report a problem in the launcher's Settings, the sooner the better (it keeps the logs of your
last five starts). It saves one zip on your Desktop with the game's logs, your settings and what's in
your PC. Your Windows user name is removed and no game files are in it. Post that zip here and tell
me what happened:
https://github.com/screambl00dyg0re/eoh-pc-releases/issues/new/choose

This is a free fan project. It's not made by, affiliated with or endorsed by Bandai Namco,
CyberConnect2, Sony or Shueisha. It is not sold, and no donations are taken. No game files are
included. The only things in here from the game are its logo, its promotional picture and one picture
taken in it with Photo Mode, all in the launcher. They belong to its owners (see Credits).

Credits
- The game: JoJo's Bizarre Adventure: Eyes of Heaven, by CyberConnect2 and Bandai Namco
  Entertainment. The game, its characters, and the logo and pictures in the launcher belong to their
  owners:
  (c) Hirohiko Araki / SHUEISHA, (c) LUCKY LAND COMMUNICATIONS / SHUEISHA, JoJo's Animation
  Project, (c) BANDAI NAMCO Entertainment Inc.
- Felipe Prado: SpartanPort / gow3_pc, the God of War III PC port this port is built on.
- deadinside28 (bloodborne_pc) and Supermedo (bloodborne_pc for Windows): the native ports
  SpartanPort comes from.
- The shadPS4 team: the shadPS4 video core used for graphics.
- cuesta4: the shadPS4 fork (eltutz branch) whose rendering fixes the GPU code includes.
- NVIDIA DLSS and NVIDIA Reflex: this software uses NVIDIA DLSS and NVIDIA Reflex through NVIDIA
  Streamline. NVIDIA, GeForce RTX, DLSS and Reflex are trademarks and/or registered trademarks of
  NVIDIA Corporation.
- AMD FidelityFX Super Resolution (FSR 3.1 and FSR 4), Copyright Advanced Micro Devices, Inc.
  FSR 4's shader files were built by the Q2RTX project from AMD's FSR 4 source.
- SMAA by Jorge Jimenez, Jose I. Echevarria, Belen Masia, Fernando Navarro and Diego Gutierrez.
- vgmstream (Adam Gashlin and others): the decoder for the game's own menu sounds.
- LibAtrac9 by Alex Barney; Dear ImGui; FFmpeg; SDL; miniz; sirit; half; magic_enum;
  the DejaVu fonts.

Licences
This port is free software under the GNU General Public License, version 2 or later (LICENSE).
Its source code is published with every release.
This Windows package as a whole is passed on under version 3 of that licence (the "or later"
choice), because the FFmpeg build in it is GPL version 3, and some libraries are under the Apache
License 2.0 (OpenSSL, LLVM's libc++), which works with GPL version 3:
https://www.gnu.org/licenses/gpl-3.0.html
The licences of the parts it includes are in the licenses folder:
- NVIDIA DLSS (nvngx_dlss.dll) and Reflex (NvLowLatencyVk.dll): NVIDIA's own licences
  (nvngx_dlss.license.txt, reflex.license.txt).
- NVIDIA Streamline (sl.*.dll): MIT (streamline.txt).
- AMD FSR 4 files (fsr4_shaders): MIT (fsr4_shaders\LICENSE-FSR4-v07.txt).
- AMD FidelityFX FSR 3.1: MIT (fidelityfx-fsr.txt). SMAA: MIT (smaa.txt).
- The G.722.1 decoder from vgmstream (menu sounds, built into the program): ISC (g7221.txt).
- cpp-httplib (online play, built into the program): MIT, https://github.com/yhirose/cpp-httplib
- The other DLLs in bin come from MSYS2 (https://packages.msys2.org), each under its own
  open-source licence. licenses\msys2-packages.txt names the exact package, version and licence
  of each one. The source code of every GPL, LGPL and MPL one (the exact versions shipped here)
  is published with every release as a separate download, "third-party sources"; the others'
  source is at https://repo.msys2.org/mingw/sources under the names in that list.
