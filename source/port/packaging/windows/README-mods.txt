Mods
====

Put mod archives (.cpk files) in this folder and start the game. Each file inside a mod
replaces the game's file with the same path, for example data/ui/cmn/PS4/cmn_button00.xfbin.
Your game folder is never changed: take a mod out of this folder and the original is back.

- Up to 5 archives are loaded, in file-name order. When two mods change the same file, the one
  later in that order wins, so rename them (01-..., 02-...) to choose.
- The archives use CRI's .cpk format, the same as the game's own files in data\sim. Mods made
  for the PS4 version of Eyes of Heaven work when their files keep the game's paths.
- Something broke? Move the mods out of this folder and try again before reporting a problem,
  and say which mods you use when you do report one.

Making a mod: the port's source code has two small tools in port/tools/eoh-mods (Python 3).
cpk_list.py lists and unpacks files from the game's archives, and cpk_pack.py packs a folder of
changed files back into a .cpk for this folder.
